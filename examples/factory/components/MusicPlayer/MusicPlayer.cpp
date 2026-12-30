/*
 * SPDX-FileCopyrightText: 2023-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "MusicPlayer.hpp"
#include <cstdlib>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "esp_brookesia.hpp"
#ifdef ESP_UTILS_LOG_TAG
#undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "BS:MusicPlayer"
#include "esp_lib_utils.h"
#include "sdkconfig.h"
#include "board.h"
#include "gui_music/lv_demo_music.h"
#include "gui_music/lv_demo_music_main.h"

#define MUSIC_DIR BOARD_SPIFFS_MOUNT_POINT "/music"

LV_IMG_DECLARE(img_app_musicplayer);

static const char *TAG = "MusicPlayer";

static void destroy_file_iterator(file_iterator_instance_t **iterator)
{
    if (!iterator || !*iterator) {
        return;
    }
    file_iterator_instance_t *instance = *iterator;
    if (instance->list) {
        for (size_t i = 0; i < instance->count; ++i) {
            free(instance->list[i]);
        }
        free(instance->list);
    }
    free(const_cast<char *>(instance->directory_path));
    free(instance);
    *iterator = nullptr;
}

namespace esp_brookesia::apps
{

    MusicPlayer *MusicPlayer::_instance = nullptr;

    MusicPlayer *MusicPlayer::requestInstance(bool use_status_bar, bool use_navigation_bar)
    {
        if (_instance == nullptr)
        {
            _instance = new MusicPlayer(use_status_bar, use_navigation_bar);
        }
        return _instance;
    }

    MusicPlayer::MusicPlayer(bool use_status_bar, bool use_navigation_bar) : App("MusicPlayer", &img_app_musicplayer, true, use_status_bar, use_navigation_bar),
                                                                             _file_iterator(NULL)
    {
    }

    MusicPlayer::~MusicPlayer()
    {
        close();
    }

    bool MusicPlayer::run(void)
    {
        ESP_UTILS_LOGD("Run");

        if (_player_active || _ui_active || _file_iterator) {
            (void)close();
        }

        esp_err_t ret = board_player_init();
        if (ret != ESP_OK)
        {
            ESP_LOGE(TAG, "Audio player initialization failed: %s", esp_err_to_name(ret));
            return false;
        }
        _player_active = true;

        ret = board_file_instance_init(MUSIC_DIR, &_file_iterator);
        if (ret != ESP_OK || !_file_iterator)
        {
            ESP_LOGE(TAG, "Scan music directory failed: %s", esp_err_to_name(ret));
            (void)board_player_del();
            _player_active = false;
            _file_iterator = nullptr;
            return false;
        }

        ESP_LOGI(
            TAG,
            "Loaded %u music track(s) from %s",
            static_cast<unsigned>(file_iterator_get_count(_file_iterator)),
            MUSIC_DIR
        );
        lv_demo_music(lv_scr_act(), _file_iterator);
        _ui_active = true;
        return true;
    }

    bool MusicPlayer::back(void)
    {
        ESP_UTILS_LOGD("Back");
        // If the app needs to exit, call notifyCoreClosed() to notify the core to close the app
        ESP_UTILS_CHECK_FALSE_RETURN(notifyCoreClosed(), false, "Notify core closed failed");
        return true;
    }

    bool MusicPlayer::close(void)
    {
        ESP_UTILS_LOGD("Close");
        bool ok = true;

        if (_ui_active) {
            lv_demo_music_close();
            _ui_active = false;
        }

        if (_player_active) {
            esp_err_t pause_ret = audio_player_pause();
            if (pause_ret != ESP_OK && pause_ret != ESP_ERR_INVALID_STATE) {
                ESP_LOGW(TAG, "Pause audio player failed: %s", esp_err_to_name(pause_ret));
                ok = false;
            }
            esp_err_t delete_ret = board_player_del();
            if (delete_ret != ESP_OK) {
                ESP_LOGE(TAG, "Delete audio player failed: %s", esp_err_to_name(delete_ret));
                ok = false;
            } else {
                _player_active = false;
            }
        }

        /* Deleting the player only stops its own output path, so release the
         * shared codec devices as well. */
        esp_err_t stop_ret = board_codec_dev_stop();
        if (stop_ret != ESP_OK) {
            ESP_LOGW(TAG, "Release codec devices failed: %s", esp_err_to_name(stop_ret));
            ok = false;
        }

        /* Keep the iterator alive if the audio task could not be stopped; a
         * later close attempt can then finish without leaving stale state. */
        if (_file_iterator && !_player_active) {
            destroy_file_iterator(&_file_iterator);
        }
        return ok;
    }

    bool MusicPlayer::init()
    {
        ESP_UTILS_LOGD("Init");
        return true;
    }

    bool MusicPlayer::deinit()
    {
        ESP_UTILS_LOGD("Deinit");
        return close();
    }

    bool MusicPlayer::pause()
    {
        ESP_UTILS_LOGD("Pause: stop playback and release the shared audio path");

        if (_player_active) {
            // Remember whether music was running so resume() can continue it.
            _resume_playback = (audio_player_get_state() == AUDIO_PLAYER_STATE_PLAYING);

            if (_ui_active) {
                lv_demo_music_pause();
            } else {
                esp_err_t pause_ret = audio_player_pause();
                if (pause_ret != ESP_OK && pause_ret != ESP_ERR_INVALID_STATE) {
                    ESP_LOGW(TAG, "Pause audio player failed: %s", esp_err_to_name(pause_ret));
                }
            }

            // Wait briefly for audio_task to leave PLAYING so an in-flight write
            // or EOF mute callback does not race with the next foreground app.
            const TickType_t wait_start = xTaskGetTickCount();
            while (audio_player_get_state() == AUDIO_PLAYER_STATE_PLAYING &&
                    (xTaskGetTickCount() - wait_start) < pdMS_TO_TICKS(250)) {
                vTaskDelay(pdMS_TO_TICKS(10));
            }

            // Close the ES8389 playback and record devices so the next app that needs audio
            // (SpecAnalyzer, Xiaozhi, ...) gets the shared I2S path immediately.
            esp_err_t stop_ret = board_codec_dev_stop();
            if (stop_ret != ESP_OK) {
                ESP_LOGW(TAG, "Release codec devices failed: %s", esp_err_to_name(stop_ret));
            }
        }

        return true;
    }

    bool MusicPlayer::resume()
    {
        ESP_UTILS_LOGD("Resume: reopen the audio path and continue playback");

        if (!_player_active) {
            return true;
        }

        // Reopen with the audio player's own track format so a 44.1 kHz track
        // does not resume at 16 kHz after XiaozhiApp or SpecAnalyzer ran.
        esp_err_t ret = board_codec_init();
        if (ret == ESP_OK) {
            ret = board_player_resume_codec();
        }
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Reopen audio codec failed: %s", esp_err_to_name(ret));
            return false;
        }

        if (_resume_playback) {
            if (_ui_active) {
                lv_demo_music_resume();
            } else {
                esp_err_t resume_ret = audio_player_resume();
                if (resume_ret != ESP_OK && resume_ret != ESP_ERR_INVALID_STATE) {
                    ESP_LOGW(TAG, "Resume audio player failed: %s", esp_err_to_name(resume_ret));
                    return false;
                }
            }
            _resume_playback = false;
        }

        return true;
    }

    // The app is a singleton owned by itself; the registry must not delete it.
    ESP_UTILS_REGISTER_PLUGIN_WITH_CONSTRUCTOR(systems::base::App, MusicPlayer, "MusicPlayer", []()
    {
        return std::shared_ptr<MusicPlayer>(MusicPlayer::requestInstance(), [](MusicPlayer *) {});
    })

} // namespace esp_brookesia::apps
