#include "WlanPage.hpp"
#include "../Settings.hpp"
#include "SettingsUI.hpp"

#define ESP_UTILS_LOG_TAG "BS:WlanPage"
#include "esp_lib_utils.h"

#include <algorithm>
#include <string.h>

LV_IMG_DECLARE(wifi_1);
LV_IMG_DECLARE(wifi_2);
LV_IMG_DECLARE(wifi_3);
LV_IMG_DECLARE(wifi_4);

namespace esp_brookesia::apps
{
    namespace
    {
        constexpr intptr_t DIALOG_ACTION_DISMISS = 0;
        constexpr intptr_t DIALOG_ACTION_FORGET = 1;
        constexpr lv_coord_t DIALOG_MAX_WIDTH = 560;
        constexpr lv_coord_t WIFI_WAVE_ICON_SIZE = 32;
        constexpr uint32_t WIFI_WAVE_PERIOD_MS = 1400;
        constexpr uint32_t REFRESH_SPIN_PERIOD_MS = 1200;
        constexpr lv_coord_t SCAN_BAR_HEIGHT = 4;
        constexpr uint32_t SCAN_BAR_PERIOD_MS = 1350;

        void wifi_wave_anim_exec_cb(void *var, int32_t value)
        {
            auto *img = static_cast<lv_obj_t *>(var);
            const lv_image_dsc_t *target = &wifi_4;
            lv_opa_t opa = LV_OPA_COVER;

            if (value < 22) {
                target = &wifi_1;
            } else if (value < 44) {
                target = &wifi_2;
            } else if (value < 66) {
                target = &wifi_3;
            } else if (value < 86) {
                target = &wifi_4;
            } else {
                target = &wifi_4;
                // Smoothly fade down toward the dim base silhouette before restarting from wifi_1.
                const int32_t fade_step = value - 86;
                opa = static_cast<lv_opa_t>(LV_OPA_COVER - (fade_step * (LV_OPA_COVER - LV_OPA_20)) / 14);
            }

            if (lv_image_get_src(img) != target) {
                lv_image_set_src(img, target);
            }
            if (lv_obj_get_style_image_opa(img, LV_PART_MAIN) != opa) {
                lv_obj_set_style_image_opa(img, opa, LV_PART_MAIN);
            }
        }

        void refresh_icon_rot_exec_cb(void *var, int32_t angle)
        {
            lv_obj_set_style_transform_rotation(static_cast<lv_obj_t *>(var), angle, LV_PART_MAIN);
        }

        void scan_bar_anim_exec_cb(void *var, int32_t progress)
        {
            auto *indicator = static_cast<lv_obj_t *>(var);
            lv_obj_t *track = lv_obj_get_parent(indicator);
            if (track == nullptr) {
                return;
            }
            const int32_t track_w = lv_obj_get_width(track);
            if (track_w <= 0) {
                return;
            }

            // Indeterminate sliding bar matching Scheme D:
            // 0%: left -38%, width 34% -> 50%: left 32%, width 46% -> 100%: left 105%, width 28%.
            int32_t left_pct = 0;
            int32_t width_pct = 34;
            if (progress <= 500) {
                left_pct = -38 + (70 * progress) / 500;
                width_pct = 34 + (12 * progress) / 500;
            } else {
                const int32_t p = progress - 500;
                left_pct = 32 + (73 * p) / 500;
                width_pct = 46 - (18 * p) / 500;
            }

            lv_obj_set_width(indicator, (track_w * width_pct) / 100);
            lv_obj_set_x(indicator, (track_w * left_pct) / 100);
        }

        lv_obj_t *create_wifi_wave_indicator(lv_obj_t *parent)
        {
            lv_obj_t *container = lv_obj_create(parent);
            lv_obj_remove_style_all(container);
            lv_obj_set_size(container, WIFI_WAVE_ICON_SIZE, WIFI_WAVE_ICON_SIZE);
            lv_obj_remove_flag(container, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_remove_flag(container, LV_OBJ_FLAG_SCROLLABLE);

            const lv_color_t accent = lv_color_hex(settings_ui::COLOR_ACCENT);

            // Dim full-signal silhouette so unlit arcs stay subtly visible.
            lv_obj_t *base = lv_image_create(container);
            lv_image_set_src(base, &wifi_4);
            lv_obj_set_style_image_recolor(base, accent, LV_PART_MAIN);
            lv_obj_set_style_image_recolor_opa(base, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_image_opa(base, LV_OPA_20, LV_PART_MAIN);
            lv_obj_center(base);

            // Active wave cycling wifi_1 -> wifi_2 -> wifi_3 -> wifi_4.
            lv_obj_t *wave = lv_image_create(container);
            lv_image_set_src(wave, &wifi_1);
            lv_obj_set_style_image_recolor(wave, accent, LV_PART_MAIN);
            lv_obj_set_style_image_recolor_opa(wave, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_image_opa(wave, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_center(wave);

            lv_anim_t anim;
            lv_anim_init(&anim);
            lv_anim_set_var(&anim, wave);
            lv_anim_set_values(&anim, 0, 100);
            lv_anim_set_duration(&anim, WIFI_WAVE_PERIOD_MS);
            lv_anim_set_repeat_count(&anim, LV_ANIM_REPEAT_INFINITE);
            lv_anim_set_path_cb(&anim, lv_anim_path_linear);
            lv_anim_set_exec_cb(&anim, wifi_wave_anim_exec_cb);
            lv_anim_start(&anim);

            return container;
        }

        // Dim a control and ignore touches. LV_STATE_DISABLED is avoided because the theme's disabled
        // recolor turns the dark rows light grey.
        void set_row_enabled(lv_obj_t *obj, bool enabled)
        {
            if (enabled) {
                lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_set_style_opa(obj, LV_OPA_COVER, LV_PART_MAIN);
            } else {
                lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_set_style_opa(obj, LV_OPA_40, LV_PART_MAIN);
            }
        }

        const lv_image_dsc_t *signal_icon(int8_t rssi)
        {
            if (rssi >= -55) {
                return &wifi_4;
            }
            if (rssi >= -67) {
                return &wifi_3;
            }
            if (rssi >= -78) {
                return &wifi_2;
            }
            return &wifi_1;
        }

        // Scanning while the station joins an AP makes the association fail.
        bool link_is_joining()
        {
            board_wifi_link_t link = {};
            board_wifi_service_get_link(&link);
            return link.state == BOARD_WIFI_LINK_CONNECTING || link.state == BOARD_WIFI_LINK_ASSOCIATED;
        }

        void copy_ssid(char *dst, size_t dst_size, const uint8_t *src, size_t src_len)
        {
            size_t len = std::min(src_len, dst_size - 1);
            memcpy(dst, src, len);
            dst[len] = '\0';
        }

        bool is_unsupported_auth_mode(wifi_auth_mode_t authmode)
        {
            switch (authmode) {
            case WIFI_AUTH_WEP:
            case WIFI_AUTH_WPA_ENTERPRISE:
            case WIFI_AUTH_WPA2_ENTERPRISE:
            case WIFI_AUTH_WPA3_ENTERPRISE:
            case WIFI_AUTH_WPA2_WPA3_ENTERPRISE:
            case WIFI_AUTH_WPA3_ENT_192:
            case WIFI_AUTH_WAPI_PSK:
            case WIFI_AUTH_OWE:
            case WIFI_AUTH_DPP:
                return true;
            default:
                return false;
            }
        }
    } // namespace

    WlanPage *WlanPage::_instance = nullptr;

    WlanPage *WlanPage::requestInstance(bool use_status_bar, bool use_navigation_bar)
    {
        if (_instance == nullptr)
        {
            _instance = new WlanPage(use_status_bar, use_navigation_bar);
        }
        return _instance;
    }

    WlanPage::WlanPage(bool use_status_bar, bool use_navigation_bar)
        : App("WLAN", nullptr, true, use_status_bar, use_navigation_bar)
    {
    }

    WlanPage::~WlanPage() {}

    bool WlanPage::run()
    {
        ESP_UTILS_LOGI("WlanPage Run");

        if (!board_wifi_service_is_ready()) {
            ESP_UTILS_LOGE("Wi-Fi service is not available");
        }

        subscribeEvents();
        page_paused = false;
        pending_events.store(0);
        target_disconnect_count.store(0);
        {
            std::lock_guard<std::mutex> lock(shared_mutex);
            scan_records.clear();
            scan_error = ESP_OK;
            target_connecting_ssid[0] = '\0';
        }
        createUi();

        ui_timer = lv_timer_create(ui_timer_cb, UI_POLL_PERIOD_MS, this);
        if (ui_timer == nullptr) {
            ESP_UTILS_LOGE("Create WLAN UI timer failed");
        }

        if (board_wifi_service_is_enabled()) {
            setUiState(UiState::Scanning);
            requestScan();
        } else {
            setUiState(UiState::Off);
        }
        return true;
    }

    bool WlanPage::back()
    {
        ESP_UTILS_LOGI("WlanPage Back");

        if (dialog != nullptr) {
            closeDialog(false);
            return true;
        }
        if (ui_state == UiState::Password) {
            setUiState(UiState::Idle);
            return true;
        }

        Settings::requestInstance()->showRootPage();
        return true;
    }

    bool WlanPage::close()
    {
        ESP_UTILS_LOGI("WlanPage Close");

        if (ui_timer != nullptr) {
            lv_timer_delete(ui_timer);
            ui_timer = nullptr;
        }

        esp_wifi_service_scan_handle_t scan_handle = board_wifi_service_get_scan_handle();
        if (scan_handle != nullptr) {
            esp_wifi_service_scan_remove_cb(scan_handle, wifi_scan_done_cb);
        }

        // If the user leaves while a newly entered, unverified password is still connecting, roll
        // back the saved profile so wrong credentials are not left at high priority in NVS.
        // An already-saved profile can safely finish connecting in the background.
        if (ui_state == UiState::Connecting && !connecting_with_saved_profile && connecting_ssid[0] != '\0') {
            board_wifi_link_t link = {};
            board_wifi_service_get_link(&link);
            const bool already_connected = (link.state == BOARD_WIFI_LINK_GOT_IP) &&
                                           (strcmp(link.ssid, connecting_ssid) == 0);
            if (!already_connected) {
                ESP_UTILS_LOGW("Closing WLAN page during active connect to %s, rolling back", connecting_ssid);
                rollbackConnectingProfile(true);
            }
        }

        destroyUi();
        page_paused = false;
        pending_events.store(0);
        target_disconnect_count.store(0);
        {
            std::lock_guard<std::mutex> lock(shared_mutex);
            scan_records.clear();
            scan_error = ESP_OK;
            target_connecting_ssid[0] = '\0';
        }
        memset(wifi_pwd, 0, sizeof(wifi_pwd));
        memset(connecting_ssid, 0, sizeof(connecting_ssid));
        memset(forget_target_ssid, 0, sizeof(forget_target_ssid));
        memset(&previous_profile, 0, sizeof(previous_profile));
        ignore_next_disconnect = false;
        restore_profile_on_fail = false;
        connecting_with_saved_profile = false;
        connecting_is_open = false;
        ui_state = UiState::Off;
        scan_deferred = false;
        return true;
    }

    bool WlanPage::pause()
    {
        ESP_UTILS_LOGI("WlanPage Pause");
        page_paused = true;

        if (ui_timer != nullptr) {
            lv_timer_pause(ui_timer);
        }

        esp_wifi_service_scan_handle_t scan_handle = board_wifi_service_get_scan_handle();
        if (scan_handle != nullptr) {
            esp_wifi_service_scan_remove_cb(scan_handle, wifi_scan_done_cb);
        }
        scan_deferred = false;

        if (ui_state == UiState::Scanning) {
            setUiState(UiState::Idle);
        }
        return true;
    }

    bool WlanPage::resume()
    {
        ESP_UTILS_LOGI("WlanPage Resume");
        page_paused = false;

        if (ui_timer != nullptr) {
            lv_timer_resume(ui_timer);
        }

        if (page_root == nullptr) {
            return true;
        }

        if (!board_wifi_service_is_enabled()) {
            if (ui_state != UiState::Off) {
                setUiState(UiState::Off);
            }
            return true;
        }

        if (ui_state == UiState::Off) {
            setUiState(UiState::Idle);
        } else if (ui_state == UiState::Idle) {
            board_wifi_link_t link = {};
            board_wifi_service_get_link(&link);
            if (link.state != rendered_link.state || strcmp(link.ssid, rendered_link.ssid) != 0) {
                rebuildList();
            }
        }
        return true;
    }

    void WlanPage::subscribeEvents()
    {
        if (events_subscribed) {
            return;
        }

        // Subscribed for the lifetime of the page object: unsubscribing by event id would also drop
        // the subscriptions of other apps.
        esp_err_t ret = board_wifi_service_subscribe(BOARD_WIFI_EVENT_ANY, wifi_service_event_cb, this);
        if (ret != ESP_OK) {
            ESP_UTILS_LOGE("Subscribe Wi-Fi service events failed: %s", esp_err_to_name(ret));
            return;
        }
        events_subscribed = true;
    }

    void WlanPage::createUi()
    {
        destroyUi();
        lv_obj_clean(lv_scr_act());

        page_root = settings_ui::create_page(lv_scr_act(), Settings::requestInstance()->getContentTopInset());
        lv_obj_t *back_btn = settings_ui::create_header(page_root, "WLAN", [](lv_event_t *e) {
            lv_async_call([](void *param) {
                auto *page = static_cast<WlanPage *>(param);
                if (page == nullptr || page->page_root == nullptr || page->page_paused ||
                    lv_obj_get_screen(page->page_root) != lv_scr_act()) {
                    return;
                }
                if (page->ui_state == UiState::Password) {
                    page->setUiState(UiState::Idle);
                } else {
                    Settings::requestInstance()->showRootPage();
                }
            }, lv_event_get_user_data(e));
        }, this);

        lv_obj_t *header = (back_btn != nullptr) ? lv_obj_get_parent(back_btn) : nullptr;
        if (header != nullptr) {
            refresh_btn = lv_button_create(header);
            lv_obj_set_size(refresh_btn, settings_ui::HEADER_BUTTON_SIZE, settings_ui::HEADER_BUTTON_SIZE);
            lv_obj_align(refresh_btn, LV_ALIGN_RIGHT_MID, -settings_ui::HEADER_BUTTON_EDGE_MARGIN, 0);
            lv_obj_set_style_radius(refresh_btn, 8, LV_PART_MAIN);
            lv_obj_set_style_border_width(refresh_btn, 0, LV_PART_MAIN);
            lv_obj_set_style_shadow_width(refresh_btn, 0, LV_PART_MAIN);
            lv_obj_set_style_bg_opa(refresh_btn, LV_OPA_TRANSP, LV_PART_MAIN);
            lv_obj_set_style_bg_color(refresh_btn, lv_color_hex(settings_ui::COLOR_SURFACE_PRESSED), LV_STATE_PRESSED);
            lv_obj_set_style_bg_opa(refresh_btn, LV_OPA_COVER, LV_STATE_PRESSED);
            lv_obj_add_event_cb(refresh_btn, refresh_event_cb, LV_EVENT_CLICKED, this);

            refresh_icon = lv_label_create(refresh_btn);
            lv_label_set_text(refresh_icon, LV_SYMBOL_REFRESH);
            lv_obj_set_style_text_font(refresh_icon, &lv_font_montserrat_26, LV_PART_MAIN);
            lv_obj_set_style_text_color(refresh_icon, lv_color_hex(settings_ui::COLOR_PRIMARY_TEXT), LV_PART_MAIN);
            lv_obj_set_style_transform_pivot_x(refresh_icon, lv_pct(50), LV_PART_MAIN);
            lv_obj_set_style_transform_pivot_y(refresh_icon, lv_pct(50), LV_PART_MAIN);
            lv_obj_center(refresh_icon);

            // Indeterminate scanning progress bar along the bottom edge of the header (Scheme D).
            scan_bar_track = lv_obj_create(header);
            lv_obj_remove_style_all(scan_bar_track);
            lv_obj_set_size(scan_bar_track, lv_pct(100), SCAN_BAR_HEIGHT);
            lv_obj_align(scan_bar_track, LV_ALIGN_BOTTOM_MID, 0, 0);
            lv_obj_set_style_bg_color(scan_bar_track, lv_color_hex(settings_ui::COLOR_SURFACE), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(scan_bar_track, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_remove_flag(scan_bar_track, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_remove_flag(scan_bar_track, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_add_flag(scan_bar_track, LV_OBJ_FLAG_HIDDEN);

            scan_bar_indicator = lv_obj_create(scan_bar_track);
            lv_obj_remove_style_all(scan_bar_indicator);
            lv_obj_set_size(scan_bar_indicator, lv_pct(34), lv_pct(100));
            lv_obj_set_style_radius(scan_bar_indicator, LV_RADIUS_CIRCLE, LV_PART_MAIN);
            lv_obj_set_style_bg_color(scan_bar_indicator, lv_color_hex(0x0077AA), LV_PART_MAIN);
            lv_obj_set_style_bg_grad_color(scan_bar_indicator, lv_color_hex(settings_ui::COLOR_ACCENT), LV_PART_MAIN);
            lv_obj_set_style_bg_grad_dir(scan_bar_indicator, LV_GRAD_DIR_HOR, LV_PART_MAIN);
            lv_obj_set_style_bg_opa(scan_bar_indicator, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_remove_flag(scan_bar_indicator, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_remove_flag(scan_bar_indicator, LV_OBJ_FLAG_SCROLLABLE);
        }

        settings_ui::init_list_styles(style_list, style_list_btn, style_list_text, style_list_btn_pressed);

        list1 = settings_ui::create_content_list(page_root);
        lv_obj_add_style(list1, &style_list, LV_PART_MAIN);

        settings_ui::add_section(list1, "Network", style_list_text);

        lv_obj_t *wlan_btn = lv_list_add_button(list1, nullptr, "Wi-Fi");
        lv_obj_add_style(wlan_btn, &style_list_btn, LV_PART_MAIN);
        settings_ui::use_ellipsis_for_button_label(wlan_btn);

        wlan_switch = lv_switch_create(wlan_btn);
        lv_obj_set_size(wlan_switch, 64, 36);
        lv_obj_add_event_cb(wlan_switch, switch_event_cb, LV_EVENT_VALUE_CHANGED, this);
        // Only the switch is interactive. LV_STATE_DISABLED would also grey out the switch because
        // the theme's disabled recolor is applied to children.
        lv_obj_remove_flag(wlan_btn, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_update_layout(page_root);
        lv_coord_t content_width = lv_obj_get_width(page_root) - settings_ui::PAGE_HORIZONTAL_MARGIN * 2;
        lv_coord_t keyboard_height = lv_obj_get_height(page_root) * 38 / 100;
        if (keyboard_height > 420) {
            keyboard_height = 420;
        } else if (keyboard_height < 260) {
            keyboard_height = 260;
        }
        if (content_width < 1) {
            content_width = 1;
        }

        password_title = lv_label_create(page_root);
        lv_label_set_text(password_title, "Connect to network");
        lv_label_set_long_mode(password_title, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(password_title, content_width);
        lv_obj_set_style_text_font(password_title, &lv_font_montserrat_24, LV_PART_MAIN);
        lv_obj_set_style_text_color(password_title, lv_color_hex(settings_ui::COLOR_PRIMARY_TEXT), LV_PART_MAIN);
        lv_obj_align(password_title, LV_ALIGN_TOP_MID, 0, settings_ui::PAGE_HEADER_HEIGHT + 16);
        lv_obj_add_flag(password_title, LV_OBJ_FLAG_HIDDEN);

        ta = lv_textarea_create(page_root);
        lv_obj_add_flag(ta, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_size(ta, content_width, 64);
        lv_obj_align(ta, LV_ALIGN_TOP_MID, 0, settings_ui::PAGE_HEADER_HEIGHT + 62);

        lv_textarea_set_one_line(ta, true);
        lv_textarea_set_password_mode(ta, true);
        lv_textarea_set_max_length(ta, 63);
        lv_textarea_set_password_show_time(ta, 1500);
        lv_textarea_set_placeholder_text(ta, "Enter password...");
        lv_obj_set_style_bg_color(ta, lv_color_hex(settings_ui::COLOR_SURFACE), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(ta, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_color(ta, lv_color_hex(settings_ui::COLOR_BORDER), LV_PART_MAIN);
        lv_obj_set_style_border_width(ta, 2, LV_PART_MAIN);
        lv_obj_set_style_radius(ta, 6, LV_PART_MAIN);
        lv_obj_set_style_text_color(ta, lv_color_hex(settings_ui::COLOR_PRIMARY_TEXT), LV_PART_MAIN);
        lv_obj_set_style_text_color(ta, lv_color_hex(settings_ui::COLOR_SECONDARY_TEXT), LV_PART_TEXTAREA_PLACEHOLDER);
        lv_obj_set_style_text_font(ta, &lv_font_montserrat_20, LV_PART_MAIN);
        lv_obj_set_style_text_font(ta, &lv_font_montserrat_20, LV_PART_TEXTAREA_PLACEHOLDER);
        lv_obj_set_style_bg_color(ta, lv_color_white(), LV_PART_CURSOR);
        lv_obj_set_style_bg_opa(ta, LV_OPA_COVER, LV_PART_CURSOR);
        lv_obj_add_event_cb(ta, kb_event_cb, LV_EVENT_READY, this);

        kb = lv_keyboard_create(page_root);
        lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_size(kb, content_width, keyboard_height);
        lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, -20);
        lv_keyboard_set_mode(kb, LV_KEYBOARD_MODE_TEXT_LOWER);
        lv_obj_set_style_pad_all(kb, 8, LV_PART_MAIN);
        lv_obj_set_style_pad_row(kb, 6, LV_PART_MAIN);
        lv_obj_set_style_pad_column(kb, 6, LV_PART_MAIN);
        lv_obj_set_style_bg_color(kb, lv_color_hex(0x181818), LV_PART_MAIN);
        lv_obj_set_style_border_color(kb, lv_color_hex(settings_ui::COLOR_BORDER), LV_PART_MAIN);
        lv_obj_set_style_border_width(kb, 2, LV_PART_MAIN);
        lv_obj_set_style_radius(kb, 6, LV_PART_MAIN);
        lv_obj_set_style_bg_color(kb, lv_color_hex(0x333333), LV_PART_ITEMS);
        lv_obj_set_style_text_color(kb, lv_color_hex(settings_ui::COLOR_PRIMARY_TEXT), LV_PART_ITEMS);
        lv_obj_set_style_text_font(kb, &lv_font_montserrat_18, LV_PART_ITEMS);
        lv_obj_set_style_border_color(kb, lv_color_hex(0x555555), LV_PART_ITEMS);
        lv_obj_set_style_border_width(kb, 1, LV_PART_ITEMS);
        lv_obj_set_style_radius(kb, 4, LV_PART_ITEMS);
        lv_keyboard_set_textarea(kb, ta);
        lv_obj_add_event_cb(kb, kb_event_cb, LV_EVENT_ALL, this);
    }

    void WlanPage::destroyUi()
    {
        if (page_root == nullptr) {
            return;
        }

        lv_obj_del(page_root);
        page_root = nullptr;
        list1 = nullptr;
        wlan_switch = nullptr;
        refresh_btn = nullptr;
        refresh_icon = nullptr;
        scan_bar_track = nullptr;
        scan_bar_indicator = nullptr;
        dialog = nullptr;
        dialog_footer = nullptr;
        password_title = nullptr;
        ta = nullptr;
        kb = nullptr;
        connected_text = nullptr;
        conn_btn = nullptr;
        available_text = nullptr;
        wifi_btns.clear();
        settings_ui::reset_list_styles(style_list, style_list_btn, style_list_text, style_list_btn_pressed);
    }

    void WlanPage::setUiState(UiState state)
    {
        ui_state = state;
        if (state == UiState::Scanning) {
            scan_start_tick = lv_tick_get();
        } else {
            scan_deferred = false;
        }
        if (page_root == nullptr) {
            return;
        }

        if (state != UiState::Password) {
            hidePasswordInput();
        }

        if (state != UiState::Off) {
            lv_obj_add_state(wlan_switch, LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(wlan_switch, LV_STATE_CHECKED);
        }
        if (state == UiState::Connecting) {
            lv_obj_add_state(wlan_switch, LV_STATE_DISABLED);
        } else {
            lv_obj_remove_state(wlan_switch, LV_STATE_DISABLED);
        }

        if (refresh_btn != nullptr) {
            if (state == UiState::Idle || state == UiState::Scanning) {
                lv_obj_remove_flag(refresh_btn, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(refresh_btn, LV_OBJ_FLAG_HIDDEN);
            }
            if (state == UiState::Scanning) {
                lv_obj_remove_flag(refresh_btn, LV_OBJ_FLAG_CLICKABLE);
                if (refresh_icon != nullptr) {
                    lv_obj_set_style_text_color(refresh_icon, lv_color_hex(settings_ui::COLOR_ACCENT), LV_PART_MAIN);
                    lv_anim_delete(refresh_icon, refresh_icon_rot_exec_cb);
                    lv_anim_t anim;
                    lv_anim_init(&anim);
                    lv_anim_set_var(&anim, refresh_icon);
                    lv_anim_set_values(&anim, 0, 3600);
                    lv_anim_set_duration(&anim, REFRESH_SPIN_PERIOD_MS);
                    lv_anim_set_repeat_count(&anim, LV_ANIM_REPEAT_INFINITE);
                    lv_anim_set_path_cb(&anim, lv_anim_path_linear);
                    lv_anim_set_exec_cb(&anim, refresh_icon_rot_exec_cb);
                    lv_anim_start(&anim);
                }
            } else {
                lv_obj_add_flag(refresh_btn, LV_OBJ_FLAG_CLICKABLE);
                if (refresh_icon != nullptr) {
                    lv_anim_delete(refresh_icon, refresh_icon_rot_exec_cb);
                    lv_obj_set_style_transform_rotation(refresh_icon, 0, LV_PART_MAIN);
                    lv_obj_set_style_text_color(refresh_icon, lv_color_hex(settings_ui::COLOR_PRIMARY_TEXT), LV_PART_MAIN);
                }
            }
        }

        if (scan_bar_track != nullptr && scan_bar_indicator != nullptr) {
            if (state == UiState::Scanning) {
                lv_obj_remove_flag(scan_bar_track, LV_OBJ_FLAG_HIDDEN);
                lv_anim_delete(scan_bar_indicator, scan_bar_anim_exec_cb);
                lv_anim_t anim;
                lv_anim_init(&anim);
                lv_anim_set_var(&anim, scan_bar_indicator);
                lv_anim_set_values(&anim, 0, 1000);
                lv_anim_set_duration(&anim, SCAN_BAR_PERIOD_MS);
                lv_anim_set_repeat_count(&anim, LV_ANIM_REPEAT_INFINITE);
                lv_anim_set_path_cb(&anim, lv_anim_path_ease_in_out);
                lv_anim_set_exec_cb(&anim, scan_bar_anim_exec_cb);
                lv_anim_start(&anim);
            } else {
                lv_anim_delete(scan_bar_indicator, scan_bar_anim_exec_cb);
                lv_obj_add_flag(scan_bar_track, LV_OBJ_FLAG_HIDDEN);
            }
        }

        // Connection progress is shown inline, so only the password editor hides the list.
        if (state == UiState::Password) {
            lv_obj_add_flag(list1, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(list1, LV_OBJ_FLAG_HIDDEN);
            rebuildList();
        }
    }

    void WlanPage::clearListRows()
    {
        if (connected_text != nullptr) {
            lv_obj_del(connected_text);
            connected_text = nullptr;
        }
        if (conn_btn != nullptr) {
            lv_obj_del(conn_btn);
            conn_btn = nullptr;
        }
        if (available_text != nullptr) {
            lv_obj_del(available_text);
            available_text = nullptr;
        }
        for (auto row : wifi_btns) {
            lv_obj_del(row);
        }
        wifi_btns.clear();
    }

    lv_obj_t *WlanPage::addListRow(const char *text)
    {
        lv_obj_t *row = lv_list_add_button(list1, nullptr, text);
        lv_obj_add_style(row, &style_list_btn, LV_PART_MAIN);
        lv_obj_add_style(row, &style_list_btn_pressed, LV_STATE_PRESSED);
        settings_ui::use_ellipsis_for_button_label(row);
        return row;
    }

    void WlanPage::addRowProgress(lv_obj_t *row, const char *text)
    {
        lv_obj_t *status = lv_label_create(row);
        lv_label_set_text(status, text);
        lv_obj_set_style_text_font(status, &lv_font_montserrat_20, LV_PART_MAIN);
        lv_obj_set_style_text_color(status, lv_color_hex(settings_ui::COLOR_SECONDARY_TEXT), LV_PART_MAIN);
        create_wifi_wave_indicator(row);
    }

    void WlanPage::rebuildList()
    {
        if (list1 == nullptr) {
            return;
        }

        const int32_t scroll_y = lv_obj_get_scroll_y(list1);
        clearListRows();
        board_wifi_link_t link = {};
        board_wifi_service_get_link(&link);
        rendered_link = link;
        if (ui_state == UiState::Off) {
            return;
        }

        const bool connecting = ui_state == UiState::Connecting;
        const bool scanning = ui_state == UiState::Scanning;

        // The board tracks the link from boot, so an automatic connection that started before the
        // page opened is listed too.
        const char *link_ssid = connecting ? connecting_ssid : link.ssid;
        if (connecting || link.state != BOARD_WIFI_LINK_IDLE) {
            connected_text = settings_ui::add_section(list1, "Connected WLAN", style_list_text);
            conn_btn = addListRow(link_ssid);
            if (connecting || link.state == BOARD_WIFI_LINK_CONNECTING) {
                lv_obj_remove_flag(conn_btn, LV_OBJ_FLAG_CLICKABLE);
                addRowProgress(conn_btn, "Connecting...");
            } else {
                lv_obj_add_event_cb(conn_btn, conn_btn_event_cb, LV_EVENT_CLICKED, this);
                if (link.state == BOARD_WIFI_LINK_GOT_IP) {
                    lv_obj_t *state_icon = lv_label_create(conn_btn);
                    lv_label_set_text(state_icon, LV_SYMBOL_OK);
                    lv_obj_set_style_text_font(state_icon, &lv_font_montserrat_26, LV_PART_MAIN);
                } else {
                    // Associated but still waiting for an address.
                    addRowProgress(conn_btn, "Obtaining IP...");
                }
            }
        }

        available_text = settings_ui::add_section(list1, "Available WLAN", style_list_text);

        // Previous results stay visible while a new scan runs, so say that one is in progress.
        if (scanning) {
            lv_obj_t *scan_row = addListRow(scan_deferred ? "Waiting for connection to finish..." : "Scanning...");
            lv_obj_remove_flag(scan_row, LV_OBJ_FLAG_CLICKABLE);
            if (lv_obj_t *label = settings_ui::get_button_label(scan_row); label != nullptr) {
                lv_obj_set_style_text_font(label, &lv_font_montserrat_20, LV_PART_MAIN);
                lv_obj_set_style_text_color(label, lv_color_hex(settings_ui::COLOR_SECONDARY_TEXT), LV_PART_MAIN);
            }
            if (!scan_deferred) {
                lv_obj_t *badge = lv_label_create(scan_row);
                lv_label_set_text(badge, "Searching");
                lv_obj_set_style_text_font(badge, &lv_font_montserrat_20, LV_PART_MAIN);
                lv_obj_set_style_text_color(badge, lv_color_hex(settings_ui::COLOR_ACCENT), LV_PART_MAIN);
            }
            wifi_btns.push_back(scan_row);
        }

        size_t shown = 0;
        for (size_t i = 0; i < ap_list.size(); ++i) {
            const ApInfo &ap = ap_list[i];
            if (strcmp(ap.ssid, link_ssid) == 0) {
                continue;
            }

            lv_obj_t *wifi_btn = addListRow(ap.ssid);
            lv_obj_set_user_data(wifi_btn, reinterpret_cast<void *>(i));
            lv_obj_add_event_cb(wifi_btn, ap_btn_event_cb, LV_EVENT_CLICKED, this);

            lv_obj_t *icon = lv_image_create(wifi_btn);
            lv_image_set_src(icon, signal_icon(ap.rssi));

            // Other networks cannot be picked while a connection started from this page is running.
            set_row_enabled(wifi_btn, !connecting);
            wifi_btns.push_back(wifi_btn);
            shown++;
        }

        if (shown == 0 && !scanning) {
            lv_obj_t *hint = lv_list_add_text(list1, connecting ? "Connecting to network..." : "No networks found");
            lv_obj_add_style(hint, &style_list_text, LV_PART_MAIN);
            wifi_btns.push_back(hint);
        }

        // Rebuilding recreates every row; keep the user's place in the list, except while
        // connecting so the "Connecting..." row at the top is always visible.
        lv_obj_update_layout(list1);
        lv_obj_scroll_to_y(list1, connecting ? 0 : scroll_y, LV_ANIM_OFF);
    }

    void WlanPage::showPasswordInput(const ApInfo &ap)
    {
        selected_ap = ap;
        setUiState(UiState::Password);

        lv_label_set_text_fmt(password_title, "Connect to %s", ap.ssid);
        lv_obj_remove_flag(password_title, LV_OBJ_FLAG_HIDDEN);
        lv_textarea_set_text(ta, "");
        lv_obj_remove_flag(ta, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_state(ta, LV_STATE_FOCUSED);
        lv_keyboard_set_textarea(kb, ta);
        lv_obj_remove_flag(kb, LV_OBJ_FLAG_HIDDEN);
    }

    void WlanPage::hidePasswordInput()
    {
        if (password_title != nullptr) {
            lv_obj_add_flag(password_title, LV_OBJ_FLAG_HIDDEN);
        }
        if (ta != nullptr) {
            lv_textarea_set_text(ta, "");
            lv_obj_add_flag(ta, LV_OBJ_FLAG_HIDDEN);
        }
        if (kb != nullptr) {
            lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
        }
    }

    void WlanPage::createDialog(const char *title, const char *text)
    {
        closeDialog(false);
        if (page_root == nullptr) {
            return;
        }

        // Owned by the page (not lv_layer_top) so it never shows over other apps and is deleted with
        // the page. The backdrop swallows touches meant for the page behind it.
        dialog = lv_obj_create(page_root);
        lv_obj_remove_style_all(dialog);
        lv_obj_set_size(dialog, lv_pct(100), lv_pct(100));
        lv_obj_set_style_bg_color(dialog, lv_color_black(), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(dialog, LV_OPA_60, LV_PART_MAIN);
        lv_obj_add_flag(dialog, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(dialog, LV_OBJ_FLAG_SCROLLABLE);

        lv_coord_t width = lv_obj_get_width(page_root) - settings_ui::PAGE_HORIZONTAL_MARGIN * 2;
        if (width > DIALOG_MAX_WIDTH) {
            width = DIALOG_MAX_WIDTH;
        }

        lv_obj_t *panel = lv_obj_create(dialog);
        lv_obj_remove_style_all(panel);
        lv_obj_set_size(panel, width, LV_SIZE_CONTENT);
        lv_obj_center(panel);
        lv_obj_set_style_bg_color(panel, lv_color_hex(settings_ui::COLOR_SURFACE), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_color(panel, lv_color_hex(settings_ui::COLOR_BORDER), LV_PART_MAIN);
        lv_obj_set_style_border_width(panel, 1, LV_PART_MAIN);
        lv_obj_set_style_radius(panel, 12, LV_PART_MAIN);
        lv_obj_set_style_pad_all(panel, 28, LV_PART_MAIN);
        lv_obj_set_style_pad_row(panel, 16, LV_PART_MAIN);
        lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
        lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *title_label = lv_label_create(panel);
        lv_label_set_text(title_label, title);
        lv_label_set_long_mode(title_label, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(title_label, lv_pct(100));
        lv_obj_set_style_text_font(title_label, &lv_font_montserrat_26, LV_PART_MAIN);
        lv_obj_set_style_text_color(title_label, lv_color_hex(settings_ui::COLOR_PRIMARY_TEXT), LV_PART_MAIN);

        lv_obj_t *text_label = lv_label_create(panel);
        lv_label_set_text(text_label, text);
        lv_label_set_long_mode(text_label, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_width(text_label, lv_pct(100));
        lv_obj_set_style_text_font(text_label, &lv_font_montserrat_20, LV_PART_MAIN);
        lv_obj_set_style_text_color(text_label, lv_color_hex(settings_ui::COLOR_SECONDARY_TEXT), LV_PART_MAIN);

        dialog_footer = lv_obj_create(panel);
        lv_obj_remove_style_all(dialog_footer);
        lv_obj_set_size(dialog_footer, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_top(dialog_footer, 8, LV_PART_MAIN);
        lv_obj_set_style_pad_column(dialog_footer, 12, LV_PART_MAIN);
        lv_obj_set_flex_flow(dialog_footer, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(dialog_footer, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_remove_flag(dialog_footer, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_move_foreground(dialog);
    }

    void WlanPage::addDialogButton(const char *text, intptr_t action, bool primary)
    {
        if (dialog_footer == nullptr) {
            return;
        }

        lv_obj_t *btn = lv_button_create(dialog_footer);
        lv_obj_set_size(btn, LV_SIZE_CONTENT, 56);
        lv_obj_set_style_pad_hor(btn, 28, LV_PART_MAIN);
        lv_obj_set_style_radius(btn, 8, LV_PART_MAIN);
        lv_obj_set_style_shadow_width(btn, 0, LV_PART_MAIN);
        lv_obj_set_style_border_width(btn, 0, LV_PART_MAIN);
        lv_obj_set_style_bg_color(btn, lv_color_hex(primary ? settings_ui::COLOR_ACCENT : settings_ui::COLOR_SURFACE_PRESSED),
                                  LV_PART_MAIN);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(btn, lv_color_hex(settings_ui::COLOR_BORDER), LV_STATE_PRESSED);
        lv_obj_set_user_data(btn, reinterpret_cast<void *>(action));
        lv_obj_add_event_cb(btn, dialog_btn_event_cb, LV_EVENT_CLICKED, this);

        lv_obj_t *label = lv_label_create(btn);
        lv_label_set_text(label, text);
        lv_obj_set_style_text_font(label, &lv_font_montserrat_22, LV_PART_MAIN);
        lv_obj_set_style_text_color(label, lv_color_hex(settings_ui::COLOR_PRIMARY_TEXT), LV_PART_MAIN);
        lv_obj_center(label);
    }

    void WlanPage::closeDialog(bool async)
    {
        forget_target_ssid[0] = '\0';
        if (dialog == nullptr) {
            return;
        }
        if (async) {
            // Called from a dialog button: the button must outlive its own event.
            lv_obj_delete_async(dialog);
        } else {
            lv_obj_delete(dialog);
        }
        dialog = nullptr;
        dialog_footer = nullptr;
    }

    void WlanPage::showMessage(const char *title, const char *text)
    {
        createDialog(title, text);
        addDialogButton("OK", DIALOG_ACTION_DISMISS, true);
    }

    void WlanPage::showForgetConfirm()
    {
        board_wifi_link_t link = {};
        board_wifi_service_get_link(&link);
        if ((link.state != BOARD_WIFI_LINK_ASSOCIATED && link.state != BOARD_WIFI_LINK_GOT_IP) ||
            link.ssid[0] == '\0') {
            return;
        }

        createDialog(link.ssid, "Forget this network? The saved password will be removed.");
        strlcpy(forget_target_ssid, link.ssid, sizeof(forget_target_ssid));
        addDialogButton("Cancel", DIALOG_ACTION_DISMISS, false);
        addDialogButton("Forget", DIALOG_ACTION_FORGET, true);
    }

    void WlanPage::requestScan()
    {
        if (page_paused) {
            return;
        }
        if (link_is_joining()) {
            if (!scan_deferred) {
                ESP_UTILS_LOGI("Wi-Fi is connecting, defer scan until the attempt finishes");
                scan_deferred = true;
                if (ui_state == UiState::Scanning) {
                    rebuildList();  // Show the waiting hint instead of "Scanning..."
                }
            }
            return;
        }
        scan_deferred = false;

        esp_wifi_service_scan_handle_t scan_handle = board_wifi_service_get_scan_handle();
        esp_err_t ret = ESP_ERR_INVALID_STATE;
        if (scan_handle != nullptr) {
            ret = esp_wifi_service_scan_request(scan_handle, nullptr, wifi_scan_done_cb, this);
        }
        if (ret == ESP_OK) {
            scan_start_tick = lv_tick_get();
        } else {
            ESP_UTILS_LOGW("Request Wi-Fi scan failed: %s", esp_err_to_name(ret));
            if (ui_state == UiState::Scanning) {
                setUiState(UiState::Idle);
            }
        }
    }

    void WlanPage::startConnect(const ApInfo &ap, const char *password, bool using_saved_profile)
    {
        esp_wifi_service_profile_mgr_t profile_mgr = board_wifi_service_get_profile_manager();
        if (profile_mgr == nullptr) {
            showMessage("Wi-Fi unavailable", "The Wi-Fi service is not running.");
            setUiState(UiState::Idle);
            return;
        }

        strlcpy(connecting_ssid, ap.ssid, sizeof(connecting_ssid));
        strlcpy(wifi_pwd, password ? password : "", sizeof(wifi_pwd));
        connecting_with_saved_profile = using_saved_profile;
        connecting_is_open = (ap.authmode == WIFI_AUTH_OPEN);

        // Remember an existing profile so a failed attempt with a new password can be rolled back.
        // If we are retrying a previously saved profile and it fails, delete it instead so the user
        // will be prompted for the updated password on the next tap.
        restore_profile_on_fail = !using_saved_profile &&
            (esp_wifi_service_profile_mgr_get(profile_mgr, connecting_ssid, &previous_profile) == ESP_OK);

        bool was_associated_same = false;
        bool was_connecting = false;
        bool was_connecting_same = false;
        {
            board_wifi_link_t link = {};
            board_wifi_service_get_link(&link);
            const bool same_ssid = (strcmp(link.ssid, connecting_ssid) == 0);
            was_associated_same = (link.state == BOARD_WIFI_LINK_ASSOCIATED ||
                                   link.state == BOARD_WIFI_LINK_GOT_IP) && same_ssid;
            was_connecting = (link.state == BOARD_WIFI_LINK_CONNECTING);
            was_connecting_same = was_connecting && same_ssid;
        }

        {
            std::lock_guard<std::mutex> lock(shared_mutex);
            strlcpy(target_connecting_ssid, connecting_ssid, sizeof(target_connecting_ssid));
        }
        target_disconnect_count.store(0);
        pending_events.fetch_and(~(PENDING_CONNECTED | PENDING_DISCONNECTED | PENDING_GOT_IP | PENDING_CONNECT_FAILED));

        bool aborted_same_connecting = false;
        if (was_connecting) {
            // Abort an in-flight background auto-connect so esp_wifi_connect() does not collide
            // with ST_CONNECTING on the co-processor.
            esp_err_t disc_ret = board_wifi_disconnect();
            aborted_same_connecting = was_connecting_same && (disc_ret == ESP_OK);
        }

        // Reconnecting to the current SSID (or aborting an in-flight attempt to it) first
        // disconnects from it; that event is not a failure.
        ignore_next_disconnect = was_associated_same || aborted_same_connecting;

        ESP_UTILS_LOGI("Connect to SSID: %s (%s)", connecting_ssid, using_saved_profile ? "saved" : "manual");
        setUiState(UiState::Connecting);
        connect_start_tick = lv_tick_get();

        esp_err_t ret = board_wifi_service_request_connect(connecting_ssid, wifi_pwd, CONNECT_PRIORITY, 0);
        memset(wifi_pwd, 0, sizeof(wifi_pwd));
        if (ret != ESP_OK) {
            ESP_UTILS_LOGW("Request Wi-Fi connect failed: %s", esp_err_to_name(ret));
            finishConnect(false);
        }
    }

    void WlanPage::rollbackConnectingProfile(bool abort_attempt)
    {
        esp_wifi_service_profile_mgr_t profile_mgr = board_wifi_service_get_profile_manager();
        if (profile_mgr != nullptr && connecting_ssid[0] != '\0') {
            // Do not keep retrying credentials that failed (or were never verified).
            if (restore_profile_on_fail) {
                (void)esp_wifi_service_profile_mgr_add(profile_mgr, &previous_profile);
            } else {
                (void)esp_wifi_service_profile_mgr_delete(profile_mgr, connecting_ssid);
            }
        }
        if (abort_attempt) {
            // The driver may still be trying the aborted credentials.
            (void)board_wifi_disconnect();
        }
        // Let the selector fall back to other saved networks.
        esp_err_t ret = board_wifi_service_request_reeval();
        if (ret != ESP_OK && ret != ESP_ERR_NOT_FOUND) {
            ESP_UTILS_LOGW("Request Wi-Fi re-evaluation failed: %s", esp_err_to_name(ret));
        }
    }

    void WlanPage::finishConnect(bool success, bool abort_attempt)
    {
        if (success) {
            ESP_UTILS_LOGI("Connected to SSID: %s", connecting_ssid);
        } else {
            ESP_UTILS_LOGW("Connect to SSID %s failed", connecting_ssid);
            rollbackConnectingProfile(abort_attempt);

            char text[128];
            if (connecting_is_open) {
                snprintf(text, sizeof(text),
                         "Unable to connect to %s. Please try again.",
                         connecting_ssid);
            } else if (connecting_with_saved_profile) {
                snprintf(text, sizeof(text),
                         "Unable to connect to %s with the saved password. Tap it again to enter a new password.",
                         connecting_ssid);
            } else {
                snprintf(text, sizeof(text),
                         "Unable to connect to %s. Check the password and try again.",
                         connecting_ssid);
            }
            showMessage("Connection failed", text);
        }

        {
            std::lock_guard<std::mutex> lock(shared_mutex);
            target_connecting_ssid[0] = '\0';
        }
        target_disconnect_count.store(0);
        memset(&previous_profile, 0, sizeof(previous_profile));
        restore_profile_on_fail = false;
        connecting_with_saved_profile = false;
        connecting_is_open = false;
        ignore_next_disconnect = false;
        connecting_ssid[0] = '\0';
        setUiState(UiState::Idle);
    }

    void WlanPage::forgetConnectedNetwork()
    {
        if (forget_target_ssid[0] == '\0') {
            return;
        }

        char target_ssid[33];
        strlcpy(target_ssid, forget_target_ssid, sizeof(target_ssid));
        forget_target_ssid[0] = '\0';

        esp_wifi_service_profile_mgr_t profile_mgr = board_wifi_service_get_profile_manager();
        if (profile_mgr != nullptr) {
            esp_err_t ret = esp_wifi_service_profile_mgr_delete(profile_mgr, target_ssid);
            if (ret != ESP_OK && ret != ESP_ERR_NOT_FOUND) {
                ESP_UTILS_LOGW("Delete Wi-Fi profile failed: %s", esp_err_to_name(ret));
            }
        }
        ESP_UTILS_LOGI("Forget SSID: %s", target_ssid);

        board_wifi_link_t link = {};
        board_wifi_service_get_link(&link);
        if ((link.state == BOARD_WIFI_LINK_ASSOCIATED || link.state == BOARD_WIFI_LINK_GOT_IP) &&
            strcmp(link.ssid, target_ssid) == 0) {
            // The selector re-evaluates the remaining profiles after the disconnect event.
            (void)board_wifi_disconnect();
        }
    }

    void WlanPage::applyScanRecords()
    {
        std::vector<wifi_ap_record_t> records;
        esp_err_t scan_err = ESP_OK;
        {
            std::lock_guard<std::mutex> lock(shared_mutex);
            records.swap(scan_records);
            scan_err = scan_error;
            scan_error = ESP_OK;
        }
        if (scan_err != ESP_OK) {
            ESP_UTILS_LOGW("Wi-Fi scan failed: %s", esp_err_to_name(scan_err));
            return;
        }

        struct ScanEntry {
            ApInfo ap;
            int effective_rssi;
        };

        // Keep the strongest entry per SSID, applying a 5 GHz boost for ranking so 5 GHz APs
        // are not crowded out by 2.4 GHz APs while preserving actual RSSI for icon display.
        std::vector<ScanEntry> entries;
        for (const wifi_ap_record_t &record : records) {
            if (record.ssid[0] == '\0') {
                continue;
            }
            ApInfo ap = {};
            copy_ssid(ap.ssid, sizeof(ap.ssid), record.ssid, strnlen((const char *)record.ssid, sizeof(record.ssid)));
            ap.rssi = record.rssi;
            ap.authmode = record.authmode;
            const int effective_rssi = static_cast<int>(ap.rssi) + (record.primary > 14 ? 6 : 0);

            auto it = std::find_if(entries.begin(), entries.end(), [&ap](const ScanEntry &item) {
                return strcmp(item.ap.ssid, ap.ssid) == 0;
            });
            if (it == entries.end()) {
                entries.push_back({ap, effective_rssi});
            } else {
                if (effective_rssi > it->effective_rssi) {
                    it->effective_rssi = effective_rssi;
                }
                if (ap.rssi > it->ap.rssi) {
                    it->ap = ap;
                }
            }
        }
        std::sort(entries.begin(), entries.end(), [](const ScanEntry &a, const ScanEntry &b) {
            if (a.effective_rssi != b.effective_rssi) {
                return a.effective_rssi > b.effective_rssi;
            }
            return a.ap.rssi > b.ap.rssi;
        });
        if (entries.size() > MAX_AP_NUM) {
            entries.resize(MAX_AP_NUM);
        }

        std::vector<ApInfo> results;
        results.reserve(entries.size());
        for (const ScanEntry &entry : entries) {
            results.push_back(entry.ap);
        }
        ESP_UTILS_LOGI("Wi-Fi scan done: %u records, %u networks",
                       static_cast<unsigned>(records.size()), static_cast<unsigned>(results.size()));
        ap_list.swap(results);
    }

    void WlanPage::processPendingEvents()
    {
        const uint32_t events = pending_events.exchange(0);

        if (scan_deferred && ui_state == UiState::Scanning && !link_is_joining()) {
            requestScan();
            // The hint changes from "Waiting..." to "Scanning..."; the link check below may not rebuild.
            if (ui_state == UiState::Scanning) {
                rebuildList();
            }
        }

        if (events & PENDING_SCAN_DONE) {
            applyScanRecords();
            if (ui_state == UiState::Scanning) {
                setUiState(UiState::Idle);
            } else if (ui_state == UiState::Idle) {
                rebuildList();
            }
        }

        if (ui_state == UiState::Scanning && lv_tick_elaps(scan_start_tick) > SCAN_TIMEOUT_MS) {
            ESP_UTILS_LOGW("Wi-Fi scan timed out");
            esp_wifi_service_scan_handle_t scan_handle = board_wifi_service_get_scan_handle();
            if (scan_handle != nullptr) {
                esp_wifi_service_scan_remove_cb(scan_handle, wifi_scan_done_cb);
            }
            scan_deferred = false;
            setUiState(UiState::Idle);
        }

        if (ui_state == UiState::Connecting) {
            board_wifi_link_t link = {};
            board_wifi_service_get_link(&link);
            const bool target_connected = link.state == BOARD_WIFI_LINK_GOT_IP &&
                                          strcmp(link.ssid, connecting_ssid) == 0;
            uint32_t target_disconnects = target_disconnect_count.exchange(0);
            if (target_disconnects > 0 && ignore_next_disconnect) {
                ignore_next_disconnect = false;
                --target_disconnects;
            }

            if ((events & PENDING_GOT_IP) && target_connected) {
                finishConnect(true);
            } else if (target_disconnects > 0) {
                finishConnect(false);
            } else if (events & PENDING_CONNECT_FAILED) {
                finishConnect(false);
            } else if (lv_tick_elaps(connect_start_tick) > CONNECT_TIMEOUT_MS) {
                finishConnect(false, true);
            }
            return;
        }

        // Compare against the board link snapshot each tick; this also covers attempts the selector
        // starts on its own.
        if (ui_state == UiState::Idle || ui_state == UiState::Scanning) {
            board_wifi_link_t link = {};
            board_wifi_service_get_link(&link);
            if (link.state != rendered_link.state || strcmp(link.ssid, rendered_link.ssid) != 0) {
                rebuildList();
            }
        }
    }

    void WlanPage::wifi_service_event_cb(const adf_event_t *event, void *ctx)
    {
        WlanPage *self = static_cast<WlanPage *>(ctx);
        if (self == nullptr || event == nullptr) {
            return;
        }

        uint32_t pending = 0;
        switch (event->event_id) {
        case BOARD_WIFI_EVENT_CONNECTED:
            pending = PENDING_CONNECTED;
            break;
        case BOARD_WIFI_EVENT_DISCONNECTED: {
            std::lock_guard<std::mutex> lock(self->shared_mutex);
            if (self->target_connecting_ssid[0] != '\0' &&
                event->payload != nullptr &&
                event->payload_len >= sizeof(wifi_event_sta_disconnected_t)) {
                auto *info = static_cast<const wifi_event_sta_disconnected_t *>(event->payload);
                char ssid_buf[33];
                copy_ssid(ssid_buf, sizeof(ssid_buf), info->ssid, info->ssid_len);
                if (strcmp(ssid_buf, self->target_connecting_ssid) == 0) {
                    self->target_disconnect_count.fetch_add(1);
                }
            }
            pending = PENDING_DISCONNECTED;
            break;
        }
        case BOARD_WIFI_EVENT_STA_GOT_IP:
            pending = PENDING_GOT_IP;
            break;
        case BOARD_WIFI_EVENT_STA_LOST_IP:
            pending = PENDING_LOST_IP;
            break;
        case BOARD_WIFI_EVENT_SELECTOR_SWITCH_FAILED:
            pending = PENDING_CONNECT_FAILED;
            break;
        default:
            return;
        }
        self->pending_events.fetch_or(pending);
    }

    // Runs in the event loop task: copy the raw records only, the LVGL timer does the rest.
    void WlanPage::wifi_scan_done_cb(esp_err_t scan_err, uint16_t ap_count, const wifi_ap_record_t *ap_records, void *ctx)
    {
        WlanPage *self = static_cast<WlanPage *>(ctx);
        if (self == nullptr) {
            return;
        }

        {
            std::lock_guard<std::mutex> lock(self->shared_mutex);
            self->scan_error = scan_err;
            if (scan_err == ESP_OK && ap_records != nullptr) {
                self->scan_records.assign(ap_records, ap_records + ap_count);
            } else {
                self->scan_records.clear();
            }
        }
        self->pending_events.fetch_or(PENDING_SCAN_DONE);
    }

    void WlanPage::ui_timer_cb(lv_timer_t *timer)
    {
        WlanPage *self = static_cast<WlanPage *>(lv_timer_get_user_data(timer));
        if (self != nullptr) {
            self->processPendingEvents();
        }
    }

    void WlanPage::switch_event_cb(lv_event_t *e)
    {
        WlanPage *self = static_cast<WlanPage *>(lv_event_get_user_data(e));
        lv_obj_t *sw = static_cast<lv_obj_t *>(lv_event_get_target(e));
        if (self == nullptr || sw == nullptr) {
            return;
        }

        const bool enable = lv_obj_has_state(sw, LV_STATE_CHECKED);
        if (!enable) {
            esp_wifi_service_scan_handle_t scan_handle = board_wifi_service_get_scan_handle();
            if (scan_handle != nullptr) {
                esp_wifi_service_scan_remove_cb(scan_handle, wifi_scan_done_cb);
            }
        }

        esp_err_t ret = board_wifi_service_set_enabled(enable);
        if (ret != ESP_OK) {
            ESP_UTILS_LOGW("Set Wi-Fi enabled=%d failed: %s", enable, esp_err_to_name(ret));
        }

        if (enable && ret == ESP_OK) {
            self->pending_events.fetch_and(~PENDING_SCAN_DONE);
            {
                std::lock_guard<std::mutex> lock(self->shared_mutex);
                self->scan_records.clear();
                self->scan_error = ESP_OK;
            }
            self->setUiState(UiState::Scanning);
            self->requestScan();
        } else {
            esp_wifi_service_scan_handle_t scan_handle = board_wifi_service_get_scan_handle();
            if (scan_handle != nullptr) {
                esp_wifi_service_scan_remove_cb(scan_handle, wifi_scan_done_cb);
            }
            self->pending_events.fetch_and(~PENDING_SCAN_DONE);
            {
                std::lock_guard<std::mutex> lock(self->shared_mutex);
                self->scan_records.clear();
                self->scan_error = ESP_OK;
            }
            self->setUiState(UiState::Off);
            if (enable) {
                self->showMessage("Wi-Fi unavailable", "Unable to turn on Wi-Fi.");
            }
        }
    }

    void WlanPage::refresh_event_cb(lv_event_t *e)
    {
        WlanPage *self = static_cast<WlanPage *>(lv_event_get_user_data(e));
        if (self == nullptr || self->ui_state != UiState::Idle) {
            return;
        }
        // The button is rebuilt by the scan state change; do not delete it inside its own event.
        lv_async_call([](void *param) {
            WlanPage *page = static_cast<WlanPage *>(param);
            if (page->page_root == nullptr || page->page_paused ||
                lv_obj_get_screen(page->page_root) != lv_scr_act() ||
                page->ui_state != UiState::Idle) {
                return;
            }
            page->setUiState(UiState::Scanning);
            page->requestScan();
        }, self);
    }

    void WlanPage::ap_btn_event_cb(lv_event_t *e)
    {
        WlanPage *self = static_cast<WlanPage *>(lv_event_get_user_data(e));
        lv_obj_t *btn = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
        if (self == nullptr || btn == nullptr ||
            (self->ui_state != UiState::Idle && self->ui_state != UiState::Scanning)) {
            return;
        }

        const size_t index = reinterpret_cast<size_t>(lv_obj_get_user_data(btn));
        if (index >= self->ap_list.size()) {
            return;
        }

        self->selected_ap = self->ap_list[index];
        ESP_UTILS_LOGI("Selected SSID: %s", self->selected_ap.ssid);
        // Connecting rebuilds the list, which would delete this row inside its own event.
        lv_async_call([](void *param) {
            WlanPage *page = static_cast<WlanPage *>(param);
            if (page->page_root == nullptr || page->page_paused ||
                lv_obj_get_screen(page->page_root) != lv_scr_act() ||
                (page->ui_state != UiState::Idle && page->ui_state != UiState::Scanning)) {
                return;
            }
            if (is_unsupported_auth_mode(page->selected_ap.authmode)) {
                page->showMessage("Unsupported security",
                                  "This network uses a security mode that is not supported.");
                return;
            }
            if (page->selected_ap.authmode == WIFI_AUTH_OPEN) {
                page->startConnect(page->selected_ap, "", false);
                return;
            }

            esp_wifi_service_profile_mgr_t profile_mgr = board_wifi_service_get_profile_manager();
            esp_wifi_service_profile_t saved = {};
            if (profile_mgr != nullptr &&
                esp_wifi_service_profile_mgr_get(profile_mgr, page->selected_ap.ssid, &saved) == ESP_OK &&
                (saved.flags & ESP_WIFI_SERVICE_PROFILE_FLAG_ENABLED) != 0 &&
                saved.password[0] != '\0') {
                page->startConnect(page->selected_ap, saved.password, true);
                memset(&saved, 0, sizeof(saved));
            } else {
                memset(&saved, 0, sizeof(saved));
                page->showPasswordInput(page->selected_ap);
            }
        }, self);
    }

    void WlanPage::conn_btn_event_cb(lv_event_t *e)
    {
        WlanPage *self = static_cast<WlanPage *>(lv_event_get_user_data(e));
        if (self != nullptr && (self->ui_state == UiState::Idle || self->ui_state == UiState::Scanning)) {
            self->showForgetConfirm();
        }
    }

    // Keyboard READY submits the password, CANCEL returns to the network list.
    void WlanPage::kb_event_cb(lv_event_t *e)
    {
        WlanPage *self = static_cast<WlanPage *>(lv_event_get_user_data(e));
        lv_event_code_t code = lv_event_get_code(e);
        if (self == nullptr || self->ui_state != UiState::Password) {
            return;
        }

        if (code == LV_EVENT_CANCEL) {
            self->setUiState(UiState::Idle);
            return;
        }

        if (code == LV_EVENT_READY) {
            const char *password = lv_textarea_get_text(self->ta);
            const size_t password_len = strlen(password);
            ESP_UTILS_LOGI("Wi-Fi password length: %u", static_cast<unsigned>(password_len));
            if (password_len < 8) {
                lv_label_set_text(self->password_title, "Password must be at least 8 characters");
                return;
            }
            self->startConnect(self->selected_ap, password);
        }
    }

    void WlanPage::dialog_btn_event_cb(lv_event_t *e)
    {
        WlanPage *self = static_cast<WlanPage *>(lv_event_get_user_data(e));
        lv_obj_t *btn = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
        if (self == nullptr || btn == nullptr || self->dialog == nullptr) {
            return;
        }

        const intptr_t action = reinterpret_cast<intptr_t>(lv_obj_get_user_data(btn));
        if (action == DIALOG_ACTION_FORGET) {
            self->forgetConnectedNetwork();
        }
        self->closeDialog(true);
    }
} // namespace esp_brookesia::apps
