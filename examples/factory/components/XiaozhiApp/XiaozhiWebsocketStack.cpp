/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Transport hardening wrappers for managed esp_xiaozhi:
 * 1. esp_xiaozhi leaves WebSocket (4 KB) and MQTT (6 KB) tasks with small
 *    default stacks, which MCP tools/list and TLS frames can overflow.
 * 2. esp_xiaozhi uses MQTT's default 10 s reconnect delay, colliding with
 *    XiaozhiApp's 10 s TRANSPORT_RECONNECT_FALLBACK_MS teardown timer.
 * 3. esp_xiaozhi_websocket sends text/binary frames with portMAX_DELAY, which
 *    can stall encodeAudio()/closeChannel()/destroyChat() indefinitely on a
 *    dead TCP link.
 */

#include "esp_log.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "mqtt_client.h"

namespace {

constexpr char TAG[] = "XiaozhiTransportWrap";
constexpr int MIN_WEBSOCKET_TASK_STACK = 8 * 1024;
constexpr int MIN_MQTT_TASK_STACK = 8 * 1024;
constexpr int MAX_MQTT_RECONNECT_TIMEOUT_MS = 3000;
constexpr TickType_t MAX_WS_SEND_TIMEOUT_TICKS = pdMS_TO_TICKS(3000);

TickType_t clampWsSendTimeout(TickType_t timeout)
{
    if (timeout == portMAX_DELAY || timeout > MAX_WS_SEND_TIMEOUT_TICKS) {
        return MAX_WS_SEND_TIMEOUT_TICKS;
    }
    return timeout;
}

} // namespace

extern "C" {

esp_websocket_client_handle_t __real_esp_websocket_client_init(
    const esp_websocket_client_config_t *config);

esp_websocket_client_handle_t __wrap_esp_websocket_client_init(
    const esp_websocket_client_config_t *config)
{
    if (!config || config->task_stack >= MIN_WEBSOCKET_TASK_STACK) {
        return __real_esp_websocket_client_init(config);
    }
    esp_websocket_client_config_t patched = *config;
    patched.task_stack = MIN_WEBSOCKET_TASK_STACK;
    ESP_LOGI(TAG, "WebSocket task stack: %d bytes", patched.task_stack);
    return __real_esp_websocket_client_init(&patched);
}

int __real_esp_websocket_client_send_text(
    esp_websocket_client_handle_t client,
    const char *data,
    int len,
    TickType_t timeout);

int __wrap_esp_websocket_client_send_text(
    esp_websocket_client_handle_t client,
    const char *data,
    int len,
    TickType_t timeout)
{
    return __real_esp_websocket_client_send_text(
        client, data, len, clampWsSendTimeout(timeout)
    );
}

int __real_esp_websocket_client_send_bin(
    esp_websocket_client_handle_t client,
    const char *data,
    int len,
    TickType_t timeout);

int __wrap_esp_websocket_client_send_bin(
    esp_websocket_client_handle_t client,
    const char *data,
    int len,
    TickType_t timeout)
{
    return __real_esp_websocket_client_send_bin(
        client, data, len, clampWsSendTimeout(timeout)
    );
}

esp_mqtt_client_handle_t __real_esp_mqtt_client_init(
    const esp_mqtt_client_config_t *config);

esp_mqtt_client_handle_t __wrap_esp_mqtt_client_init(
    const esp_mqtt_client_config_t *config)
{
    if (!config) {
        return __real_esp_mqtt_client_init(config);
    }
    esp_mqtt_client_config_t patched = *config;
    bool modified = false;
    if (patched.task.stack_size < MIN_MQTT_TASK_STACK) {
        patched.task.stack_size = MIN_MQTT_TASK_STACK;
        modified = true;
    }
    if (patched.network.reconnect_timeout_ms <= 0 ||
            patched.network.reconnect_timeout_ms > MAX_MQTT_RECONNECT_TIMEOUT_MS) {
        patched.network.reconnect_timeout_ms = MAX_MQTT_RECONNECT_TIMEOUT_MS;
        modified = true;
    }
    if (modified) {
        ESP_LOGI(
            TAG,
            "MQTT task stack: %d bytes, reconnect timeout: %d ms",
            patched.task.stack_size,
            patched.network.reconnect_timeout_ms
        );
    }
    return __real_esp_mqtt_client_init(&patched);
}

} // extern "C"
