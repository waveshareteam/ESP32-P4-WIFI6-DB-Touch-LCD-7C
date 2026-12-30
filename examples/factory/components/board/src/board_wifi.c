/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>
#include "esp_check.h"
#include "esp_config_storage.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "esp_service.h"
#include "esp_wifi_service.h"
#include "esp_hosted.h"

#include "board_wifi.h"

_Static_assert((int)BOARD_WIFI_EVENT_CONNECTED == (int)ESP_WIFI_SERVICE_EVENT_CONNECTED, "Wi-Fi event id mismatch");
_Static_assert((int)BOARD_WIFI_EVENT_DISCONNECTED == (int)ESP_WIFI_SERVICE_EVENT_DISCONNECTED, "Wi-Fi event id mismatch");
_Static_assert((int)BOARD_WIFI_EVENT_STA_CONFIG == (int)ESP_WIFI_SERVICE_EVENT_STA_CONFIG, "Wi-Fi event id mismatch");
_Static_assert((int)BOARD_WIFI_EVENT_STA_GOT_IP == (int)ESP_WIFI_SERVICE_EVENT_STA_GOT_IP, "Wi-Fi event id mismatch");
_Static_assert((int)BOARD_WIFI_EVENT_STA_LOST_IP == (int)ESP_WIFI_SERVICE_EVENT_STA_LOST_IP, "Wi-Fi event id mismatch");
_Static_assert((int)BOARD_WIFI_EVENT_SELECTOR_SWITCH_FAILED == (int)ESP_WIFI_SERVICE_EVENT_SELECTOR_SWITCH_FAILED, "Wi-Fi event id mismatch");

#define WIFI_SERVICE_NAME           "wifi_service"
#define WIFI_PROFILE_MAX_NUM        (8)
#define WIFI_STA_NETIF_KEY          "WIFI_STA_DEF"
#define WIFI_RECOVERY_PERIOD_US     (30ULL * 1000ULL * 1000ULL)

/* Dedicated namespace so Brookesia StorageNVS::eraseNVS() on "storage" does not wipe Wi-Fi state.
 * Existing devices are migrated transparently from "storage" on first read. */
#define WIFI_ENABLE_NVS_NAMESPACE         "wifi_cfg"
#define WIFI_ENABLE_LEGACY_NVS_NAMESPACE  "storage"
#define WIFI_ENABLE_NVS_KEY               "wifi_en"
#define WIFI_LEGACY_IMPORT_NVS_KEY        "wifi_leg_imp"

static const char *TAG = "board_wifi";

static const esp_config_storage_nvs_t s_profile_store = {
    .nvs_namespace = "wifi_svc",
    .key_primary   = "prof_p",
    .key_backup    = "prof_b",
};

/*
 * Mirrors the selector's built-in defaults (esp_wifi_service 0.5.3), which are not exported,
 * except:
 * - automatic reconnection gives up after a few consecutive failures;
 * - RSSI-low periodic re-evaluation scans are disabled so a weak 5 GHz link does not trigger
 *   full-band C5 scans every 5 s and stall real-time audio/network traffic.
 */
static const esp_wifi_service_selector_cfg_t s_selector_policy = {
    .triggers_mask = 0,
    .select_order = {
        ESP_WIFI_SERVICE_SELECTOR_CRITERION_PROBE_TRUSTED,
        ESP_WIFI_SERVICE_SELECTOR_CRITERION_QUALITY,
        ESP_WIFI_SERVICE_SELECTOR_CRITERION_PRIORITY,
    },
    .rssi = {
        .threshold_dbm = -75,
        .check_period_ms = 5000,
    },
    .probe = {
        .url = NULL,
        .check_period_min = 5,
        .timeout_ms = 5000,
        .expected_status = 204,
        .blocked_seconds = 15,
        .task = {
            .task_core = -1,
        },
    },
    .throughput = {
        .task = {
            .task_core = -1,
        },
    },
    .retry = {
        .scan_retry_ms = NULL,      /* NULL with scan_retry_num 0 keeps the built-in scan backoff */
        .scan_retry_num = 0,
        .max_connect_retry = 3,
    },
};

static esp_config_storage_t s_profile_storage;
static esp_wifi_service_profile_mgr_t s_profile_mgr;
static esp_wifi_service_t *s_wifi_service;
static adf_event_hub_t s_wifi_event_hub;
static bool s_link_events_subscribed;
static SemaphoreHandle_t s_wifi_lock;
static esp_timer_handle_t s_recovery_timer;
static _Atomic bool s_wifi_enabled;
static board_wifi_link_t s_link;
static portMUX_TYPE s_link_lock = portMUX_INITIALIZER_UNLOCKED;
static board_wifi_coprocessor_info_t s_coprocessor = {
    .chip = CONFIG_ESP_HOSTED_IDF_SLAVE_TARGET,
};

static inline bool wifi_is_enabled(void)
{
    return atomic_load_explicit(&s_wifi_enabled, memory_order_acquire);
}

static inline void wifi_set_enabled_flag(bool enable)
{
    atomic_store_explicit(&s_wifi_enabled, enable, memory_order_release);
}

static bool wifi_has_saved_profile(void)
{
    if (s_profile_mgr == NULL) {
        return false;
    }
    uint8_t count = 0;
    return esp_wifi_service_profile_mgr_count(s_profile_mgr, &count) == ESP_OK && count > 0;
}

static void wifi_recovery_stop(void)
{
    if (s_recovery_timer != NULL) {
        esp_err_t err = esp_timer_stop(s_recovery_timer);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "Stop Wi-Fi recovery timer failed: %s", esp_err_to_name(err));
        }
    }
}

static void wifi_recovery_arm(void)
{
    if (s_recovery_timer == NULL || !wifi_is_enabled() || !wifi_has_saved_profile()) {
        return;
    }
    (void)esp_timer_stop(s_recovery_timer);
    esp_err_t err = esp_timer_start_once(s_recovery_timer, WIFI_RECOVERY_PERIOD_US);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Start Wi-Fi recovery timer failed: %s", esp_err_to_name(err));
    }
}

static void wifi_recovery_timer_cb(void *arg)
{
    (void)arg;
    if (s_wifi_service == NULL || !wifi_is_enabled()) {
        return;
    }
    board_wifi_link_t link = {0};
    board_wifi_service_get_link(&link);
    if (link.state != BOARD_WIFI_LINK_IDLE || !wifi_has_saved_profile()) {
        return;
    }
    ESP_LOGI(TAG, "Wi-Fi recovery timer fired, requesting re-evaluation");
    esp_err_t err = board_wifi_service_request_reeval();
    if (err != ESP_OK && wifi_is_enabled()) {
        ESP_LOGW(TAG, "Wi-Fi recovery re-evaluation failed: %s", esp_err_to_name(err));
        wifi_recovery_arm();
    }
}

/* The query is an RPC over the hosted link, so it runs once here instead of from UI code. */
static void wifi_coprocessor_version_load(void)
{
    esp_hosted_coprocessor_fwver_t ver = {};
    esp_err_t ret = esp_hosted_get_coprocessor_fwversion(&ver);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Read %s firmware version failed: %s", s_coprocessor.chip, esp_err_to_name(ret));
        return;
    }
    s_coprocessor.major = ver.major1;
    s_coprocessor.minor = ver.minor1;
    s_coprocessor.patch = ver.patch1;
    s_coprocessor.valid = true;
    ESP_LOGI(TAG, "Co-processor %s ESP-Hosted firmware %" PRIu32 ".%" PRIu32 ".%" PRIu32, s_coprocessor.chip, s_coprocessor.major, s_coprocessor.minor, s_coprocessor.patch);
}

static void wifi_link_set(board_wifi_link_state_t state, const uint8_t *ssid, size_t ssid_len)
{
    portENTER_CRITICAL(&s_link_lock);
    s_link.state = state;
    if (ssid != NULL) {
        size_t len = ssid_len < sizeof(s_link.ssid) - 1 ? ssid_len : sizeof(s_link.ssid) - 1;
        memcpy(s_link.ssid, ssid, len);
        s_link.ssid[len] = '\0';
    } else if (state == BOARD_WIFI_LINK_IDLE) {
        s_link.ssid[0] = '\0';
    }
    portEXIT_CRITICAL(&s_link_lock);
}

/* Runs in the publisher task; keeps the link snapshot for pages that open later. */
static void wifi_link_event_handler(const adf_event_t *event, void *ctx)
{
    (void)ctx;

    switch (event->event_id) {
    case ESP_WIFI_SERVICE_EVENT_STA_CONFIG:
        if (!wifi_is_enabled()) {
            break;
        }
        if (event->payload != NULL && event->payload_len >= sizeof(esp_wifi_service_sta_config_event_t)) {
            const esp_wifi_service_sta_config_event_t *info = event->payload;
            if (info->config != NULL) {
                const uint8_t *ssid = info->config->sta.ssid;
                wifi_link_set(BOARD_WIFI_LINK_CONNECTING, ssid, strnlen((const char *)ssid, sizeof(info->config->sta.ssid)));
            }
        }
        break;
    case ESP_WIFI_SERVICE_EVENT_CONNECTED:
        if (!wifi_is_enabled()) {
            break;
        }
        if (event->payload != NULL && event->payload_len >= sizeof(wifi_event_sta_connected_t)) {
            const wifi_event_sta_connected_t *info = event->payload;
            wifi_link_set(BOARD_WIFI_LINK_ASSOCIATED, info->ssid, info->ssid_len);
        }
        break;
    case ESP_WIFI_SERVICE_EVENT_STA_GOT_IP: {
        bool accepted = false;
        if (wifi_is_enabled()) {
            portENTER_CRITICAL(&s_link_lock);
            if (s_link.state == BOARD_WIFI_LINK_ASSOCIATED || s_link.state == BOARD_WIFI_LINK_GOT_IP) {
                s_link.state = BOARD_WIFI_LINK_GOT_IP;
                accepted = true;
            }
            portEXIT_CRITICAL(&s_link_lock);
        }
        if (accepted) {
            wifi_recovery_stop();
        }
        break;
    }
    case ESP_WIFI_SERVICE_EVENT_STA_LOST_IP:
        portENTER_CRITICAL(&s_link_lock);
        if (s_link.state == BOARD_WIFI_LINK_GOT_IP) {
            s_link.state = BOARD_WIFI_LINK_ASSOCIATED;
        }
        portEXIT_CRITICAL(&s_link_lock);
        break;
    case ESP_WIFI_SERVICE_EVENT_DISCONNECTED: {
        /* Switching networks first disconnects from the old AP; keep the new attempt in that case. */
        const wifi_event_sta_disconnected_t *info =
            (event->payload != NULL && event->payload_len >= sizeof(wifi_event_sta_disconnected_t)) ? event->payload : NULL;
        portENTER_CRITICAL(&s_link_lock);
        const bool other_ap = info != NULL && s_link.state == BOARD_WIFI_LINK_CONNECTING && (info->ssid_len != strlen(s_link.ssid) || memcmp(info->ssid, s_link.ssid, info->ssid_len) != 0);
        if (!other_ap) {
            s_link.state = BOARD_WIFI_LINK_IDLE;
            s_link.ssid[0] = '\0';
        }
        const bool is_idle = (s_link.state == BOARD_WIFI_LINK_IDLE);
        portEXIT_CRITICAL(&s_link_lock);
        if (wifi_is_enabled() && is_idle) {
            wifi_recovery_arm();
        }
        break;
    }
    case ESP_WIFI_SERVICE_EVENT_SELECTOR_SWITCH_FAILED: {
        portENTER_CRITICAL(&s_link_lock);
        if (s_link.state == BOARD_WIFI_LINK_CONNECTING) {
            s_link.state = BOARD_WIFI_LINK_IDLE;
            s_link.ssid[0] = '\0';
        }
        const bool is_idle = (s_link.state == BOARD_WIFI_LINK_IDLE);
        portEXIT_CRITICAL(&s_link_lock);
        if (wifi_is_enabled() && is_idle) {
            wifi_recovery_arm();
        }
        break;
    }
    default:
        break;
    }
}

static esp_err_t wifi_enable_save(bool enable);
static void wifi_legacy_import_mark_done(void);

static bool wifi_enable_load(void)
{
    nvs_handle_t handle;
    int32_t value = 0;
    bool found = false;
    if (nvs_open(WIFI_ENABLE_NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
        found = (nvs_get_i32(handle, WIFI_ENABLE_NVS_KEY, &value) == ESP_OK);
        nvs_close(handle);
    }
    if (!found && nvs_open(WIFI_ENABLE_LEGACY_NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
        if (nvs_get_i32(handle, WIFI_ENABLE_NVS_KEY, &value) == ESP_OK) {
            found = true;
        }
        nvs_close(handle);
        if (found) {
            (void)wifi_enable_save(value != 0);
        }
    }
    return value != 0;
}

static esp_err_t wifi_enable_save(bool enable)
{
    nvs_handle_t handle;
    ESP_RETURN_ON_ERROR(nvs_open(WIFI_ENABLE_NVS_NAMESPACE, NVS_READWRITE, &handle), TAG, "Open NVS failed");
    esp_err_t ret = nvs_set_i32(handle, WIFI_ENABLE_NVS_KEY, enable ? 1 : 0);
    if (ret == ESP_OK) {
        ret = nvs_commit(handle);
    }
    nvs_close(handle);
    return ret;
}

static bool wifi_legacy_import_is_done(void)
{
    nvs_handle_t handle;
    int32_t value = 0;
    bool found = false;
    if (nvs_open(WIFI_ENABLE_NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
        found = (nvs_get_i32(handle, WIFI_LEGACY_IMPORT_NVS_KEY, &value) == ESP_OK);
        nvs_close(handle);
    }
    if (!found && nvs_open(WIFI_ENABLE_LEGACY_NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
        if (nvs_get_i32(handle, WIFI_LEGACY_IMPORT_NVS_KEY, &value) == ESP_OK && value != 0) {
            found = true;
        }
        nvs_close(handle);
        if (found) {
            wifi_legacy_import_mark_done();
        }
    }
    return value != 0;
}

static void wifi_legacy_import_mark_done(void)
{
    nvs_handle_t handle;
    esp_err_t ret = nvs_open(WIFI_ENABLE_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Open NVS for legacy import flag failed: %s", esp_err_to_name(ret));
        return;
    }
    ret = nvs_set_i32(handle, WIFI_LEGACY_IMPORT_NVS_KEY, 1);
    if (ret == ESP_OK) {
        ret = nvs_commit(handle);
    }
    nvs_close(handle);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Save legacy import flag failed: %s", esp_err_to_name(ret));
    }
}

/* Earlier firmware stored the station credentials through esp_wifi (WIFI_STORAGE_FLASH). Import them
 * once so existing devices keep connecting after the switch to the profile manager. */
static void wifi_import_legacy_config(void)
{
    if (wifi_legacy_import_is_done()) {
        return;
    }

    uint8_t count = 0;
    if (esp_wifi_service_profile_mgr_count(s_profile_mgr, &count) != ESP_OK) {
        return;
    }
    if (count > 0) {
        wifi_legacy_import_mark_done();
        return;
    }

    wifi_config_t config = {0};
    if (esp_wifi_get_config(WIFI_IF_STA, &config) != ESP_OK) {
        return;
    }
    if (config.sta.ssid[0] == '\0') {
        wifi_legacy_import_mark_done();
        return;
    }

    esp_wifi_service_profile_t profile = {
        .flags = ESP_WIFI_SERVICE_PROFILE_FLAG_ENABLED,
        .priority = 0,
    };
    size_t ssid_len = strnlen((const char *)config.sta.ssid, sizeof(config.sta.ssid));
    if (ssid_len >= sizeof(profile.ssid)) {
        ssid_len = sizeof(profile.ssid) - 1;
    }
    memcpy(profile.ssid, config.sta.ssid, ssid_len);
    profile.ssid[ssid_len] = '\0';

    size_t pass_len = strnlen((const char *)config.sta.password, sizeof(config.sta.password));
    if (pass_len >= sizeof(profile.password)) {
        pass_len = sizeof(profile.password) - 1;
    }
    memcpy(profile.password, config.sta.password, pass_len);
    profile.password[pass_len] = '\0';
    memset(&config, 0, sizeof(config));

    esp_err_t ret = esp_wifi_service_profile_mgr_add(s_profile_mgr, &profile);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "Imported legacy Wi-Fi profile '%s'", profile.ssid);
        wifi_legacy_import_mark_done();
    } else {
        ESP_LOGW(TAG, "Import legacy Wi-Fi profile failed: %s", esp_err_to_name(ret));
        if (ret == ESP_ERR_INVALID_ARG) {
            wifi_legacy_import_mark_done();
        }
    }
    memset(&profile, 0, sizeof(profile));
}

typedef struct {
    bool    has_last_working;
    char    last_working_ssid[ESP_WIFI_SERVICE_PROFILE_SSID_MAX_LEN + 1];
    bool    found;
    bool    victim_enabled;
    uint8_t victim_priority;
    char    victim_ssid[ESP_WIFI_SERVICE_PROFILE_SSID_MAX_LEN + 1];
    bool    has_fallback;
    char    fallback_ssid[ESP_WIFI_SERVICE_PROFILE_SSID_MAX_LEN + 1];
} wifi_profile_evict_ctx_t;

static bool wifi_profile_pick_evict_cb(const esp_wifi_service_profile_t *profile, void *user_ctx)
{
    wifi_profile_evict_ctx_t *ctx = (wifi_profile_evict_ctx_t *)user_ctx;
    if (!ctx->has_fallback) {
        ctx->has_fallback = true;
        strlcpy(ctx->fallback_ssid, profile->ssid, sizeof(ctx->fallback_ssid));
    }
    if (ctx->has_last_working && strcmp(profile->ssid, ctx->last_working_ssid) == 0) {
        return true;
    }
    /* Profiles are visited in insertion order; strict '<' preserves the oldest among ties. */
    const bool enabled = (profile->flags & ESP_WIFI_SERVICE_PROFILE_FLAG_ENABLED) != 0;
    if (!ctx->found ||
            (!enabled && ctx->victim_enabled) ||
            (enabled == ctx->victim_enabled && profile->priority < ctx->victim_priority)) {
        ctx->found = true;
        ctx->victim_enabled = enabled;
        ctx->victim_priority = profile->priority;
        strlcpy(ctx->victim_ssid, profile->ssid, sizeof(ctx->victim_ssid));
    }
    return true;
}

static esp_err_t wifi_ensure_profile_capacity(const char *target_ssid)
{
    if (s_profile_mgr == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_wifi_service_profile_t existing = {0};
    esp_err_t get_ret = esp_wifi_service_profile_mgr_get(s_profile_mgr, target_ssid, &existing);
    memset(&existing, 0, sizeof(existing));
    if (get_ret == ESP_OK) {
        return ESP_OK;
    }

    uint8_t count = 0;
    esp_err_t count_ret = esp_wifi_service_profile_mgr_count(s_profile_mgr, &count);
    if (count_ret != ESP_OK || count < WIFI_PROFILE_MAX_NUM) {
        return count_ret;
    }

    wifi_profile_evict_ctx_t ctx = {0};
    ctx.has_last_working = (esp_wifi_service_profile_mgr_get_last_working(
                                s_profile_mgr, ctx.last_working_ssid, sizeof(ctx.last_working_ssid)) == ESP_OK);

    esp_err_t ret = esp_wifi_service_profile_mgr_foreach(s_profile_mgr, wifi_profile_pick_evict_cb, &ctx);
    if (ret != ESP_OK) {
        return ret;
    }

    const char *victim = ctx.found ? ctx.victim_ssid : (ctx.has_fallback ? ctx.fallback_ssid : NULL);
    if (victim == NULL) {
        return ESP_ERR_NO_MEM;
    }

    ret = esp_wifi_service_profile_mgr_delete(s_profile_mgr, victim);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "Evicted Wi-Fi profile '%s' to make room for '%s'", victim, target_ssid);
    } else {
        ESP_LOGW(TAG, "Evict Wi-Fi profile '%s' failed: %s", victim, esp_err_to_name(ret));
    }
    return ret;
}

static esp_err_t wifi_service_apply_enabled(bool enable)
{
    esp_service_t *service = ESP_SERVICE_BASE(s_wifi_service);
    esp_service_state_t state = ESP_SERVICE_STATE_UNINITIALIZED;
    ESP_RETURN_ON_ERROR(esp_service_get_state(service, &state), TAG, "Query service state failed");

    if (enable) {
        if (state == ESP_SERVICE_STATE_ERROR) {
            ESP_LOGW(TAG, "Wi-Fi service in ERROR state, stopping before restart");
            ESP_RETURN_ON_ERROR(esp_service_stop(service), TAG, "Recover Wi-Fi service from ERROR failed");
            ESP_RETURN_ON_ERROR(esp_service_get_state(service, &state), TAG, "Query service state failed");
        }
        if (state != ESP_SERVICE_STATE_RUNNING) {
            ESP_RETURN_ON_ERROR(esp_service_start(service), TAG, "Start Wi-Fi service failed");
        }
        return ESP_OK;
    }

    wifi_recovery_stop();
    if (state != ESP_SERVICE_STATE_INITIALIZED && state != ESP_SERVICE_STATE_UNINITIALIZED) {
        ESP_RETURN_ON_ERROR(esp_service_stop(service), TAG, "Stop Wi-Fi service failed");
    }
    /* A pending attempt never reports back once the selector is stopped. */
    wifi_link_set(BOARD_WIFI_LINK_IDLE, NULL, 0);
    esp_err_t ret = esp_wifi_disconnect();
    if (ret != ESP_OK && ret != ESP_ERR_WIFI_NOT_CONNECT && ret != ESP_ERR_WIFI_NOT_STARTED) {
        ESP_LOGW(TAG, "Disconnect failed: %s", esp_err_to_name(ret));
    }
    return ESP_OK;
}

esp_err_t board_wifi_service_init(void)
{
    if (s_wifi_service != NULL) {
        return ESP_OK;
    }

    esp_err_t ret = ESP_OK;
    if (s_wifi_lock == NULL) {
        s_wifi_lock = xSemaphoreCreateMutex();
        ESP_RETURN_ON_FALSE(s_wifi_lock, ESP_ERR_NO_MEM, TAG, "Create Wi-Fi lock failed");
    }

    ESP_GOTO_ON_ERROR(esp_config_storage_init_nvs(&s_profile_store, &s_profile_storage), err, TAG, "Init profile storage failed");

    esp_wifi_service_profile_mgr_cfg_t profile_cfg = {
        .max_profiles = WIFI_PROFILE_MAX_NUM,
        .storage = s_profile_storage,
        .crypto = NULL,
        .crypto_extra_size = 0,
    };
    ESP_GOTO_ON_ERROR(esp_wifi_service_profile_mgr_init(&profile_cfg, &s_profile_mgr), err, TAG, "Init profile manager failed");

    if (s_recovery_timer == NULL) {
        const esp_timer_create_args_t timer_args = {
            .callback = wifi_recovery_timer_cb,
            .arg = NULL,
            .name = "wifi_recovery",
        };
        ESP_GOTO_ON_ERROR(esp_timer_create(&timer_args, &s_recovery_timer), err, TAG, "Create Wi-Fi recovery timer failed");
    }

    /* Subscribe before the service starts so the first automatic connect attempt is tracked. */
    if (!s_link_events_subscribed) {
        ESP_GOTO_ON_ERROR(board_wifi_service_subscribe(ADF_EVENT_ANY_ID, wifi_link_event_handler, NULL), err, TAG, "Subscribe Wi-Fi link events failed");
        s_link_events_subscribed = true;
    }

    /* No provisioning agents: credentials are entered from the Settings UI. */
    esp_wifi_service_config_t cfg = {
        .name = WIFI_SERVICE_NAME,
        .profile_manager = s_profile_mgr,
        .prov_list = NULL,
        .prov_num = 0,
        .selector_policy = &s_selector_policy,
    };
    /* Creating the service initializes esp_netif, the event loop and the Wi-Fi driver in STA mode. */
    ESP_GOTO_ON_ERROR(esp_wifi_service_create(&cfg, &s_wifi_service), err, TAG, "Create Wi-Fi service failed");

    // The Wi-Fi driver init above brought up the hosted link to the co-processor.
    wifi_coprocessor_version_load();

    wifi_import_legacy_config();

    const bool saved_enabled = wifi_enable_load();
    wifi_set_enabled_flag(saved_enabled);
    ESP_LOGI(TAG, "Wi-Fi service ready, enabled: %d", saved_enabled);
    if (saved_enabled) {
        ret = wifi_service_apply_enabled(true);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Start Wi-Fi service failed: %s", esp_err_to_name(ret));
            wifi_set_enabled_flag(false);
            wifi_recovery_stop();
        }
    }
    return ESP_OK;

err:
    if (s_wifi_service) {
        esp_wifi_service_destroy(s_wifi_service);
        s_wifi_service = NULL;
    }
    if (s_recovery_timer) {
        (void)esp_timer_stop(s_recovery_timer);
        (void)esp_timer_delete(s_recovery_timer);
        s_recovery_timer = NULL;
    }
    if (s_profile_mgr) {
        esp_wifi_service_profile_mgr_deinit(s_profile_mgr);
        s_profile_mgr = NULL;
    }
    if (s_profile_storage) {
        esp_config_storage_deinit(s_profile_storage);
        s_profile_storage = NULL;
    }
    return ret;
}

bool board_wifi_service_is_ready(void)
{
    return s_wifi_service != NULL;
}

esp_err_t board_wifi_get_coprocessor_info(board_wifi_coprocessor_info_t *info)
{
    ESP_RETURN_ON_FALSE(info, ESP_ERR_INVALID_ARG, TAG, "Invalid co-processor info pointer");
    *info = s_coprocessor;
    return ESP_OK;
}

esp_err_t board_wifi_service_subscribe(uint16_t event_id, adf_event_handler_t handler, void *ctx)
{
    ESP_RETURN_ON_FALSE(handler, ESP_ERR_INVALID_ARG, TAG, "Handler is NULL");

    /* Retain the service's event domain so apps can subscribe before the service is created; the
     * service later gets the same hub from adf_event_hub_create() with the same name. */
    if (s_wifi_event_hub == NULL) {
        ESP_RETURN_ON_ERROR(adf_event_hub_create(WIFI_SERVICE_NAME, &s_wifi_event_hub), TAG, "Create Wi-Fi event hub failed");
    }

    adf_event_subscribe_info_t info = ADF_EVENT_SUBSCRIBE_INFO_DEFAULT();
    info.event_id = event_id;
    info.handler = handler;
    info.handler_ctx = ctx;
    return adf_event_hub_subscribe(s_wifi_event_hub, &info);
}

esp_wifi_service_scan_handle_t board_wifi_service_get_scan_handle(void)
{
    esp_wifi_service_scan_handle_t handle = NULL;
    if (s_wifi_service) {
        (void)esp_wifi_service_get_scan_handle(s_wifi_service, &handle);
    }
    return handle;
}

esp_err_t board_wifi_service_request_connect(const char *ssid, const char *password, uint8_t priority, uint32_t wait_sec)
{
    ESP_RETURN_ON_FALSE(s_wifi_service, ESP_ERR_INVALID_STATE, TAG, "Wi-Fi service is not initialized");
    ESP_RETURN_ON_FALSE(ssid, ESP_ERR_INVALID_ARG, TAG, "SSID is NULL");
    ESP_RETURN_ON_FALSE(priority <= ESP_WIFI_SERVICE_PROFILE_PRIORITY_MAX, ESP_ERR_INVALID_ARG, TAG, "Priority out of range");

    /* The service API takes mutable buffers; copy so callers can pass string literals. */
    char ssid_buf[ESP_WIFI_SERVICE_PROFILE_SSID_MAX_LEN + 1];
    char password_buf[ESP_WIFI_SERVICE_PROFILE_PASS_MAX_LEN + 1];
    const size_t ssid_len = strlcpy(ssid_buf, ssid, sizeof(ssid_buf));
    ESP_RETURN_ON_FALSE(ssid_len > 0 && ssid_len < sizeof(ssid_buf), ESP_ERR_INVALID_ARG, TAG, "Invalid SSID length");
    if (strlcpy(password_buf, password ? password : "", sizeof(password_buf)) >= sizeof(password_buf)) {
        memset(password_buf, 0, sizeof(password_buf));
        ESP_LOGE(TAG, "Password too long");
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_wifi_lock, portMAX_DELAY);
    if (!wifi_is_enabled()) {
        xSemaphoreGive(s_wifi_lock);
        memset(password_buf, 0, sizeof(password_buf));
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t cap_ret = wifi_ensure_profile_capacity(ssid_buf);
    xSemaphoreGive(s_wifi_lock);
    if (cap_ret != ESP_OK) {
        memset(password_buf, 0, sizeof(password_buf));
        return cap_ret;
    }

    esp_err_t ret = esp_wifi_service_request_connect(s_wifi_service, ssid_buf, password_buf, priority, wait_sec);
    memset(password_buf, 0, sizeof(password_buf));
    return ret;
}

esp_err_t board_wifi_service_request_reeval(void)
{
    ESP_RETURN_ON_FALSE(s_wifi_service, ESP_ERR_INVALID_STATE, TAG, "Wi-Fi service is not initialized");

    xSemaphoreTake(s_wifi_lock, portMAX_DELAY);
    if (!wifi_is_enabled()) {
        xSemaphoreGive(s_wifi_lock);
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = esp_wifi_service_request_reeval(s_wifi_service);
    xSemaphoreGive(s_wifi_lock);
    return ret;
}

esp_wifi_service_profile_mgr_t board_wifi_service_get_profile_manager(void)
{
    return s_profile_mgr;
}

esp_err_t board_wifi_service_set_enabled(bool enable)
{
    ESP_RETURN_ON_FALSE(s_wifi_service, ESP_ERR_INVALID_STATE, TAG, "Wi-Fi service is not initialized");

    xSemaphoreTake(s_wifi_lock, portMAX_DELAY);
    const bool prev_enabled = wifi_is_enabled();
    wifi_set_enabled_flag(enable);
    esp_err_t ret = wifi_service_apply_enabled(enable);
    if (ret == ESP_OK) {
        esp_err_t save_ret = wifi_enable_save(enable);
        if (save_ret != ESP_OK) {
            ESP_LOGW(TAG, "Save Wi-Fi enable state failed: %s", esp_err_to_name(save_ret));
        }
    } else {
        wifi_set_enabled_flag(prev_enabled);
        if (!prev_enabled) {
            wifi_recovery_stop();
        }
    }
    xSemaphoreGive(s_wifi_lock);
    return ret;
}

bool board_wifi_service_is_enabled(void)
{
    return wifi_is_enabled();
}

void board_wifi_service_get_link(board_wifi_link_t *link)
{
    if (link == NULL) {
        return;
    }
    portENTER_CRITICAL(&s_link_lock);
    *link = s_link;
    portEXIT_CRITICAL(&s_link_lock);
}

bool board_wifi_service_is_connected(void)
{
    if (s_wifi_service == NULL || !wifi_is_enabled()) {
        /* esp_netif is initialized by the service. */
        return false;
    }
    portENTER_CRITICAL(&s_link_lock);
    const board_wifi_link_state_t state = s_link.state;
    portEXIT_CRITICAL(&s_link_lock);
    if (state != BOARD_WIFI_LINK_GOT_IP) {
        return false;
    }
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey(WIFI_STA_NETIF_KEY);
    if (netif == NULL) {
        return false;
    }
    esp_netif_ip_info_t info = {0};
    return esp_netif_get_ip_info(netif, &info) == ESP_OK && info.ip.addr != 0;
}

esp_err_t board_wifi_disconnect(void)
{
    return esp_wifi_disconnect();
}

esp_err_t board_wifi_set_low_latency(bool enable)
{
    return esp_wifi_set_ps(enable ? WIFI_PS_NONE : WIFI_PS_MIN_MODEM);
}
