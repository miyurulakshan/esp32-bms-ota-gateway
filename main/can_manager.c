/* file: can_manager.c */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/twai.h"
#include "esp_log.h"
#include "app_shared.h" 

static const char *TAG = "CAN"; 

#define GPIO_RX 35
#define GPIO_TX 32

// --- TUNABLE DELAYS ---
#define DELAY_BETWEEN_FRAMES_MS  10  
#define DELAY_BEFORE_ACK_CHECK   5   

// --- IDS ---
#define ID_HANDSHAKE_TX 0x017B84
#define ID_START_TX     0x027B84
#define ID_SIZE_TX      0x037B84
#define ID_DATA_TX      0x047B84
#define ID_BMS_RX       0x067B84 

#define ID_MON_1        0x032
#define ID_MON_2        0x069

// --- SUM STATUS CODES ---
#define SUM_HANDSHAKE   0xFF  
#define SUM_START       290   
#define SUM_ONGOING     8     
#define SUM_REQ_MSG     136   
#define SUM_CMP_MSG     144   
#define SUM_COMPLETE    128   
#define SUM_STOP        16    

// --- GLOBALS ---
bool waiting_for_confirmation = false;
TaskHandle_t monitor_task_handle = NULL;

uint8_t data_0x32[8] = {0};
uint8_t data_0x69[8] = {0};
volatile uint32_t last_tick_32 = 0;
volatile uint32_t last_tick_69 = 0;

// --- DRIVER MANAGEMENT ---

void stop_can_driver(void) {
    if (monitor_task_handle != NULL) {
        vTaskDelete(monitor_task_handle);
        monitor_task_handle = NULL;
    }
    twai_stop();
    twai_driver_uninstall();
}

// 1. MONITOR MODE
void monitor_task(void *arg) {
    while (1) {
        twai_message_t rx_msg;
        if (twai_receive(&rx_msg, pdMS_TO_TICKS(100)) == ESP_OK) {
            if (rx_msg.identifier == ID_MON_1) {
                memcpy(data_0x32, rx_msg.data, 8);
                last_tick_32 = xTaskGetTickCount(); 
            }
            else if (rx_msg.identifier == ID_MON_2) {
                memcpy(data_0x69, rx_msg.data, 8);
                last_tick_69 = xTaskGetTickCount(); 
            }
        }
    }
}

void start_can_monitor_mode(void) {
    stop_can_driver(); 
    twai_general_config_t g_config = TWAI_GENERAL_CONFIG_DEFAULT(GPIO_TX, GPIO_RX, TWAI_MODE_NORMAL);
    twai_timing_config_t t_config = TWAI_TIMING_CONFIG_250KBITS();
    twai_filter_config_t f_config = TWAI_FILTER_CONFIG_ACCEPT_ALL();

    if (twai_driver_install(&g_config, &t_config, &f_config) == ESP_OK) {
        twai_start();
        xTaskCreatePinnedToCore(monitor_task, "mon_task", 2048, NULL, 5, &monitor_task_handle, 1);
        ESP_LOGI(TAG, "CAN: Monitor Mode Started");
    }
}

// 2. FLASH MODE
static void init_flash_driver() {
    stop_can_driver(); 
    twai_general_config_t g_config = TWAI_GENERAL_CONFIG_DEFAULT(GPIO_TX, GPIO_RX, TWAI_MODE_NORMAL);
    g_config.tx_queue_len = 20; 
    twai_timing_config_t t_config = TWAI_TIMING_CONFIG_250KBITS(); 
    
    twai_filter_config_t f_config = {
        .acceptance_code = (ID_BMS_RX << 3),
        .acceptance_mask = ~(TWAI_STD_ID_MASK << 3),
        .single_filter = true
    };
    
    if (twai_driver_install(&g_config, &t_config, &f_config) == ESP_OK) {
        twai_start();
        ESP_LOGI(TAG, "CAN: Flash Mode Started");
    }
}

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

static void send_frame(uint32_t id, uint8_t *data) {
    twai_message_t tx_msg = { .extd = 1, .identifier = id, .data_length_code = 8 };
    memcpy(tx_msg.data, data, 8);
    twai_transmit(&tx_msg, pdMS_TO_TICKS(100));
}

void send_start_cmd() {
    uint8_t data[8] = {0x69, 0x32, 0, 0, 0, 0, 0, 0};
    send_frame(ID_START_TX, data);
}
void send_size() {
    uint8_t data[8] = {0};
    data[0] = firmware_len & 0xFF;
    data[1] = firmware_len >> 8;
    send_frame(ID_SIZE_TX, data);
}
void send_start_handshake() {
    uint8_t data[8] = {0x01, 0, 0, 0, 0, 0, 0, 0};
    send_frame(ID_HANDSHAKE_TX, data);
}
void send_reset_bms() {
    uint8_t data[8] = {0x11, 0, 0, 0, 0, 0, 0, 0};
    send_frame(ID_HANDSHAKE_TX, data);
}

// [FIXED] Reverted to Original 50ms Polling Method
static int recieve_twai_sum() {
    twai_message_t rx_msg;
    // Wait only 50ms (Short poll, like original code)
    if (twai_receive(&rx_msg, pdMS_TO_TICKS(50)) == ESP_OK) { 
        int sum = 0;
        for(int i=0; i<8; i++) sum += rx_msg.data[i];
        
        if (rx_msg.identifier == ID_BMS_RX) {
             if (waiting_for_confirmation) {
                if (sum == 40) { bms_status_code = 40; waiting_for_confirmation = false; } 
                else if (sum == 8) { waiting_for_confirmation = false; bms_status_code = 0; }
                else if (sum != 0) { bms_status_code = 50; waiting_for_confirmation = false; }
            }
            else {
                if (sum == 16) { bms_status_code = 16; waiting_for_confirmation = true; }
                else if (sum == 72) { bms_status_code = 72; }
                else if (sum == 128) { bms_status_code = 128; } 
            }
        }
        return sum;
    }
    return 0; 
}

void run_flashing_loop() {
    ESP_LOGI(TAG, "--- ENTERING FLASH MODE (Retry + Fallback) ---");
    strcpy(ota_status_msg, "Flashing...");
    ota_sent_bytes = 0;

    while (ota_sent_bytes < firmware_len) {
        
        // 1. Wait for Request (Handle 3s delay by looping forever)
        if (ota_sent_bytes > 0) {
            while (1) {
                int s = recieve_twai_sum();
                if (s == SUM_REQ_MSG) break; // Got it!
                
                // If error or user cancelled, stop
                if (bms_status_code == 50 || bms_status_code == 72) return;
                if (!SYSTEM_IS_BUSY) return;
            }
        }

        // --- RETRY LOGIC START ---
        int attempts = 0;
        bool chunk_complete = false;
        const int MAX_ATTEMPTS = 4; // 1 Initial + 3 Retries
        uint32_t current_chunk_sent = 0;

        while (attempts < MAX_ATTEMPTS && !chunk_complete) {
            attempts++;
            
            // Temporary index so we can resend exactly the same bytes
            uint32_t temp_idx = ota_sent_bytes; 
            
            // 2. Send Data (Chunk of 2)
            for (int i = 0; i < 2; i++) {
                if (temp_idx >= firmware_len) break;
                
                uint8_t chunk[8] = {0};
                int rem = firmware_len - temp_idx;
                int len = (rem > 6) ? 6 : rem;

                chunk[0] = firmware_buffer[temp_idx];
                chunk[1] = firmware_buffer[temp_idx+1];
                chunk[2] = firmware_buffer[temp_idx+2];
                chunk[3] = firmware_buffer[temp_idx+3];
                chunk[4] = firmware_buffer[temp_idx+4];
                chunk[5] = firmware_buffer[temp_idx+5];

                uint16_t crc = calcrc(chunk, 6);
                chunk[6] = crc & 0xFF; 
                chunk[7] = crc >> 8;

                send_frame(ID_DATA_TX, chunk); 
                temp_idx += len;
                
                // Wait 10ms between frames
                vTaskDelay(pdMS_TO_TICKS(DELAY_BETWEEN_FRAMES_MS));
            }

            // Save how many bytes we TRIED to send
            current_chunk_sent = temp_idx - ota_sent_bytes;
            
            vTaskDelay(pdMS_TO_TICKS(DELAY_BEFORE_ACK_CHECK));

            // 3. Wait for ACK with Timeout (200ms)
            // We poll 4 times x 50ms = 200ms total wait
            for (int wait = 0; wait < 4; wait++) {
                 int s = recieve_twai_sum();
                 
                 if (s == SUM_CMP_MSG) { 
                     chunk_complete = true;
                     break; 
                 }
                 if (s == SUM_COMPLETE) { 
                     chunk_complete = true;
                     ota_sent_bytes = firmware_len; // Special case for end
                     break; 
                 }

                 if (bms_status_code == 50 || bms_status_code == 72) return;
                 if (!SYSTEM_IS_BUSY) return;
            }

            if (!chunk_complete) {
                 ESP_LOGW(TAG, "No ACK. Retry %d/%d...", attempts, MAX_ATTEMPTS);
            }
        }
        
        // --- FALLBACK LOGIC ---
        // If we exited the loop above and chunk_complete is still false,
        // it means we exhausted retries. Now we revert to "Hanging" mode.
        if (!chunk_complete) {
             ESP_LOGE(TAG, "Retries exhausted. Waiting indefinitely...");
             while (1) {
                 int s = recieve_twai_sum();
                 
                 // If we finally get the ACK after waiting forever
                 if (s == SUM_CMP_MSG) {
                     chunk_complete = true;
                     break;
                 }
                 if (s == SUM_COMPLETE) {
                     chunk_complete = true;
                     ota_sent_bytes = firmware_len; 
                     break;
                 }

                 if (bms_status_code == 50 || bms_status_code == 72) return;
                 if (!SYSTEM_IS_BUSY) return;
             }
        }

        // Apply progress only if success
        if (chunk_complete && ota_sent_bytes < firmware_len) {
            ota_sent_bytes += current_chunk_sent;
        }
    }
}

void ota_task(void *arg) {
    init_flash_driver();
    
    strcpy(ota_status_msg, "Initializing...");
    bms_status_code = 0; 
    waiting_for_confirmation = false; 
    bool flash_done = false;

    vTaskDelay(pdMS_TO_TICKS(1000));
    send_start_cmd();
    send_size();
    send_start_handshake();
    
    int sum = 0;
    while (SYSTEM_IS_BUSY) {
        sum = recieve_twai_sum();

        if (sum == SUM_HANDSHAKE && !flash_done) {
            send_reset_bms();
            // Busy wait loop
            while(recieve_twai_sum() != SUM_START) {
                if(!SYSTEM_IS_BUSY) break;
            }
            vTaskDelay(pdMS_TO_TICKS(5000));
            send_start_cmd();
            send_size();
        }
        else if ((sum == SUM_ONGOING || sum == SUM_REQ_MSG) && !flash_done) {
            run_flashing_loop();
            flash_done = true; 
            strcpy(ota_status_msg, "Verifying...");
        }
        
        if (bms_status_code == 128) { strcpy(ota_status_msg, "Success!"); break; }
        if (bms_status_code == 50 || bms_status_code == 72) { strcpy(ota_status_msg, "Error!"); break; }
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    SYSTEM_IS_BUSY = false;
    stop_can_driver();
    start_can_monitor_mode(); 
    
    vTaskDelete(NULL);
}

esp_err_t start_can_update_task(void) {
    xTaskCreatePinnedToCore(ota_task, "ota_can_task", 4096, NULL, 5, NULL, 1);
    return ESP_OK;
}

// [NEW] Custom CAN Sender Implementation
esp_err_t send_custom_can(uint32_t id, bool is_extended, uint8_t *data, uint8_t len) {
    if (len > 8) return ESP_ERR_INVALID_ARG;

    twai_message_t tx_msg = {0};
    tx_msg.extd = is_extended ? 1 : 0;
    tx_msg.identifier = id;
    tx_msg.data_length_code = len;
    
    if (len > 0 && data != NULL) {
        memcpy(tx_msg.data, data, len);
    }

    return twai_transmit(&tx_msg, pdMS_TO_TICKS(100));
}