#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/twai.h"
#include "esp_log.h"
#include "esp_crc.h"

// Include shared resources (Buffer from Web Server)
#include "app_shared.h" 
#include "can_manager.h"

static const char *TAG = "CAN_OTA";

// --- PINS ---
#define GPIO_RX 35
#define GPIO_TX 32

// --- PROTOCOL DEFINITIONS (From ota_twai.h) ---
#define RX_MSG_ID 0x067B84
#define ID_MASTER 0x017B84  // Handshake/Reset
#define ID_START  0x027B84  // Start Command
#define ID_SIZE   0x037B84  // Size Command
#define ID_DATA   0x047B84  // Data Command

// --- TIMING (From ota_twai.h) ---
#define START_DELAY 500
#define MS_DELAY 2 
// Note: Old code logic used simple loops or delays. 
// We will use vTaskDelay to respect FreeRTOS but keep timing similar.

// --- STATUS SUM VALUES (The "Secret Sauce") ---
#define STATUS_HANDSHAKE      255  // 0xFF
#define STATUS_START_READY    290  // 0x122
#define STATUS_REQUEST_DATA   136  // 0x88
#define STATUS_COMPLETE_CHUNK 144  // 0x90

// --- STATE MACHINE ---
typedef enum {
    STATE_WAIT_HANDSHAKE,
    STATE_WAIT_START_READY,
    STATE_RECIVE_REQUEST,
    STATE_SEND_HEX_DATA,
    STATE_RECIVE_COMPLETE,
    STATE_FINISH
} ota_state_t;

// --- CRC16 (XMODEM) Implementation ---
static uint16_t calcrc(uint8_t *ptr, int count) {
    uint16_t crc = 0;
    while (--count >= 0) {
        crc = crc ^ (int) * ptr++ << 8;
        for (int i = 0; i < 8; i++) {
            if (crc & 0x8000) crc = (crc << 1) ^ 0x1021;
            else crc = crc << 1;
        }
    }
    return crc;
}

static void init_twai() {
    // Stop any existing driver
    twai_stop();
    twai_driver_uninstall();

    twai_general_config_t g_config = TWAI_GENERAL_CONFIG_DEFAULT(GPIO_TX, GPIO_RX, TWAI_MODE_NORMAL);
    g_config.tx_queue_len = 20; 
    
    // 250Kbit/s (Match old code)
    twai_timing_config_t t_config = TWAI_TIMING_CONFIG_250KBITS(); 
    twai_filter_config_t f_config = TWAI_FILTER_CONFIG_ACCEPT_ALL();

    if (twai_driver_install(&g_config, &t_config, &f_config) == ESP_OK) {
        ESP_LOGI(TAG, "CAN Driver Initialized (250kbps)");
    }
    twai_start();
}

static void send_can_msg(uint32_t id, uint8_t *data, uint8_t len) {
    twai_message_t tx_msg = { .extd = 1, .identifier = id, .data_length_code = len };
    memcpy(tx_msg.data, data, len);
    twai_transmit(&tx_msg, pdMS_TO_TICKS(100));
}

// Check incoming messages and return the SUM of bytes (Old Code Logic)
static int get_status_sum() {
    twai_message_t rx_msg;
    // Non-blocking check (0 wait), relying on loop speed
    if (twai_receive(&rx_msg, 0) == ESP_OK) {
        if (rx_msg.identifier == RX_MSG_ID) {
            int sum = 0;
            for (int i = 0; i < 8; i++) sum += rx_msg.data[i];
            return sum;
        }
    }
    return 0; // No message or wrong ID
}

void ota_task(void *arg) {
    ESP_LOGI(TAG, "Starting OTA Task (Exact Old Logic Mode)");
    
    // 1. Setup
    init_twai();
    strcpy(ota_status_msg, "Waiting for BMS...");
    
    ota_state_t state = STATE_WAIT_HANDSHAKE;
    uint32_t byte_count = 0;
    int current_sum = 0;
    bool handshake_sent = false;

    // Main Loop
    while (SYSTEM_IS_BUSY) {
        
        // Always listen for status
        int new_sum = get_status_sum();
        if (new_sum > 0) current_sum = new_sum;

        switch (state) {
            
            // --- 1. HANDSHAKE PHASE ---
            case STATE_WAIT_HANDSHAKE:
                // Wait for Sum 255 (BMS Init)
                if (current_sum == STATUS_HANDSHAKE) {
                    ESP_LOGI(TAG, "Got Handshake (255). Sending Reset...");
                    strcpy(ota_status_msg, "Resetting BMS...");
                    
                    // Send Reset: ID 0x01.., Data 0x11
                    uint8_t rst[8] = {0}; rst[0] = 0x11;
                    send_can_msg(ID_MASTER, rst, 8);
                    
                    // Clear sum so we don't loop immediately
                    current_sum = 0; 
                    state = STATE_WAIT_START_READY;
                }
                break;

            // --- 2. START UPDATE PHASE ---
            case STATE_WAIT_START_READY:
                // Wait for Sum 290 (BMS Ready for Start)
                if (current_sum == STATUS_START_READY) {
                    ESP_LOGI(TAG, "Got Ready (290). Sending Start & Size...");
                    strcpy(ota_status_msg, "Starting...");

                    // A. Send Start Command (0x69 0x32)
                    uint8_t start_cmd[8] = {0}; 
                    start_cmd[0] = 0x69; start_cmd[1] = 0x32;
                    send_can_msg(ID_START, start_cmd, 8);

                    // B. EXACT DELAY FROM OLD CODE (START_DELAY 500)
                    vTaskDelay(pdMS_TO_TICKS(START_DELAY)); 

                    // C. Send Size
                    uint8_t size_cmd[8] = {0};
                    size_cmd[0] = firmware_len & 0xFF;
                    size_cmd[1] = (firmware_len >> 8) & 0xFF;
                    send_can_msg(ID_SIZE, size_cmd, 8);

                    ESP_LOGI(TAG, "Size Sent: %d. Waiting for Request...", firmware_len);
                    byte_count = 0;
                    current_sum = 0;
                    state = STATE_RECIVE_REQUEST;
                }
                break;

            // --- 3. WAIT FOR REQUEST (136) ---
            case STATE_RECIVE_REQUEST:
                strcpy(ota_status_msg, "Flashing...");
                
                if (current_sum == STATUS_REQUEST_DATA) { // 136
                    state = STATE_SEND_HEX_DATA;
                }
                break;

            // --- 4. SEND DATA CHUNK ---
            case STATE_SEND_HEX_DATA:
                // Check if done
                if (byte_count >= firmware_len) {
                    state = STATE_FINISH;
                    break;
                }

                // Send TWO frames (12 bytes payload max) per request, matching old loop structure
                for (int i = 0; i < 2; i++) {
                    if (byte_count >= firmware_len) break;

                    uint8_t chunk[8] = {0};
                    int remaining = firmware_len - byte_count;
                    int len_to_send = (remaining > 6) ? 6 : remaining;

                    // Copy from WEB BUFFER (This is the only change from old code)
                    memcpy(chunk, &firmware_buffer[byte_count], len_to_send);

                    // Calculate CRC on the 6 data bytes
                    uint16_t crc = calcrc(chunk, 6);
                    chunk[6] = crc & 0xFF;
                    chunk[7] = crc >> 8;

                    send_can_msg(ID_DATA, chunk, 8);
                    byte_count += len_to_send;
                    
                    // Small delay between frames? Old code used CAN_SEND_DELAY (~1ms)
                    // We allow a tiny RTOS yield here
                    vTaskDelay(1); 
                }

                // Update Progress for Web UI
                ota_sent_bytes = byte_count;
                
                // Move to wait for completion ack
                current_sum = 0;
                state = STATE_RECIVE_COMPLETE;
                break;

            // --- 5. WAIT FOR COMPLETE (144) ---
            case STATE_RECIVE_COMPLETE:
                if (current_sum == STATUS_COMPLETE_CHUNK) { // 144
                    // Chunk Accepted. Go back to wait for next Request (136)
                    current_sum = 0;
                    state = STATE_RECIVE_REQUEST;
                }
                else if (current_sum == STATUS_REQUEST_DATA) { // 136
                    // Fallback: Sometimes it skips 144 and goes straight to 136
                    state = STATE_SEND_HEX_DATA;
                }
                break;

            // --- 6. FINISH ---
            case STATE_FINISH:
                ESP_LOGI(TAG, "✅ FLASHING COMPLETE!");
                strcpy(ota_status_msg, "Success");
                vTaskDelay(pdMS_TO_TICKS(2000));
                goto cleanup; // Exit task
                break;
        }

        // Preventing Watchdog Trigger
        vTaskDelay(pdMS_TO_TICKS(5));
    }

cleanup:
    twai_stop();
    twai_driver_uninstall();
    SYSTEM_IS_BUSY = false;
    // Don't free buffer here if you want to flash again without re-uploading
    // But usually good practice to clean up:
    if (firmware_buffer) { free(firmware_buffer); firmware_buffer = NULL; }
    vTaskDelete(NULL);
}

esp_err_t start_can_update_task(void) {
    TaskHandle_t task_handle;
    BaseType_t res = xTaskCreatePinnedToCore(
        ota_task, "ota_can_task", 4096, NULL, 5, &task_handle, 1 
    );
    return (res == pdPASS) ? ESP_OK : ESP_FAIL;
}