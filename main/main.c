/******************************************************************************
 * File Name   : main.c
 * Author      : Miyuru
 * Created On  : 2025-12-19
 * Description : ESP32 Wireless BMS Flasher & Monitor
 * Version     : 1.0.0
 *
 * Notes:
 * - Initializes ESP32 WiFi in SoftAP mode.
 * - Starts Web Server for OTA Firmware Uploads & Live Monitoring.
 * - Manages CAN Bus (TWAI) in two modes:
 * * Monitor Mode: Passive listening for BMS Data (0x32, 0x69).
 * * Flash Mode: Active firmware update protocol.
 * - Supports Custom CAN Message transmission via Web API.
 * - Targeted for Espressif ESP32 Microcontrollers (ESP-IDF).
 *
 * Change Log:
 * Date        Version   Author          Description
 * ----------  ---------  ---------       -------------------------------
 * 2025-12-19  1.0.0      Miyuru          Initial creation of Wireless 
 * BMS Flasher firmware.
 ******************************************************************************/



#include "nvs_flash.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "web_server.h"
#include "can_manager.h" // [NEW] Include this
#include "sdkconfig.h"

static const char *TAG = "MAIN";

static void wifi_init_softap(void) {
    esp_netif_init();
    esp_event_loop_create_default();
    esp_netif_create_default_wifi_ap();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&cfg);

    wifi_config_t wifi_config = {
        .ap = {
            .ssid = CONFIG_ESP_WIFI_SSID,
            .ssid_len = strlen(CONFIG_ESP_WIFI_SSID),
            .channel = CONFIG_ESP_WIFI_CHANNEL,
            .password = CONFIG_ESP_WIFI_PASSWORD,
            .max_connection = CONFIG_ESP_MAX_STA_CONN,
            .authmode = WIFI_AUTH_WPA2_PSK
        },
    };

    if (strlen(CONFIG_ESP_WIFI_PASSWORD) == 0) {
        wifi_config.ap.authmode = WIFI_AUTH_OPEN;
    }

    if (esp_wifi_set_mode(WIFI_MODE_AP) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to set WiFi Mode");
        return;
    }
    if (esp_wifi_set_config(WIFI_IF_AP, &wifi_config) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to set WiFi Config");
        return;
    }
    
    esp_wifi_start();
    ESP_LOGI(TAG, "WiFi Started. SSID: %s", CONFIG_ESP_WIFI_SSID);
}

void app_main(void) {
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
      ESP_ERROR_CHECK(nvs_flash_erase());
      ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    wifi_init_softap();
    
    // [NEW] Start listening for 0x32/0x64 immediately
    start_can_monitor_mode();

    start_webserver();
}