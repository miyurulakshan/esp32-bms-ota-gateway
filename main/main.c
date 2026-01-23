/******************************************************************************
 * File Name    : main.c
 * Author       : Miyuru Lakshan
 * Created On   : 2026-01-10
 * Description  : ESP32 Wireless BMS Flasher & Monitor (Master Entry Point)
 * Version      : 1.0.0
 *
 * System Overview:
 * This firmware transforms an ESP32 into a wireless bridge for Battery 
 * Management Systems (BMS). It creates a WiFi Access Point to serve a 
 * web-based dashboard for live telemetry and Over-The-Air (OTA) firmware 
 * updates via the CAN bus.
 *
 * Detailed Functionality:
 * 1. WiFi & Network (Kconfig):
 * - Operating Mode: SoftAP (Access Point).
 * - Config: SSID, Password, and Channel defined in project configuration.
 *
 * 2. Web Server (web_server.c):
 * - [cite_start]Serves a Single Page Application (SPA) embedded in 'web_page.h'[cite: 2].
 * - API Endpoints:
 * * /api/data   : Streams live BMS telemetry (JSON).
 * * /api/upload : Receives firmware (.hex), verifies SHA-256 hash.
 * * /api/flash  : Initiates the CAN flashing state machine.
 * * /api/send_can : Injects custom CAN frames via user request.
 *
 * 3. CAN Bus Manager (can_manager.c):
 * - Driver: ESP-IDF TWAI (Two-Wire Automotive Interface).
 * - Mode A: Monitor (Passive)
 * * [cite_start]Listens for ID 0x032 (Normal Data) and 0x069 (Debug/Cells)[cite: 4, 5].
 * * Parses multiplexed frames based on Byte 0 index.
 * - Mode B: Flash (Active)
 * * Implements a handshake protocol (Handshake -> Start -> Data -> Ack).
 * * Handles firmware block transfer with CRC checksums.
 *
 * 4. Data Structures (bms_data.h):
 * - Organizes raw CAN bytes into:
 * * NormalData: Pack V, Current, SOC, SOH, Min/Max Cells.
 * * DebugData: Individual cell voltages (24 cells) and temperatures.
 * * [cite_start]ChargeData: Energy counters[cite: 3].
 *
 * Change Log:
 * Date        Version    Author          Description
 * ----------  ---------  ---------       -------------------------------
 * 2025-12-19  1.0.0      Miyuru Lakshan         Initial release. Integrated 
 * WiFi SoftAP, Web Server, and 
 * dual-mode CAN driver logic.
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