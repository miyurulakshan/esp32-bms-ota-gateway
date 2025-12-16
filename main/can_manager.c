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

// --- IDS ---
#define ID_HANDSHAKE_TX 0x017B84
#define ID_START_TX     0x027B84
#define ID_SIZE_TX      0x037B84
#define ID_DATA_TX      0x047B84
#define ID_BMS_RX       0x067B84 

// --- SUM STATUS CODES ---
#define SUM_HANDSHAKE   0xFF  
#define SUM_START       290   
#define SUM_ONGOING     8     
#define SUM_REQ_MSG     136   
#define SUM_CMP_MSG     144   
#define SUM_COMPLETE    128   
#define SUM_STOP        16    

// --- HARDWARE FILTER ---
static const twai_filter_config_t f_config_bms = {
    .acceptance_code = (ID_BMS_RX << 3),
    .acceptance_mask = ~(TWAI_STD_ID_MASK << 3),
    .single_filter = true
};

// State variable to track the "02" sequence
static bool waiting_for_confirmation = false;

static void init_twai() {
    twai_stop();
    twai_driver_uninstall();
    
    twai_general_config_t g_config = TWAI_GENERAL_CONFIG_DEFAULT(GPIO_TX, GPIO_RX, TWAI_MODE_NORMAL);
    g_config.tx_queue_len = 20; 
    twai_timing_config_t t_config = TWAI_TIMING_CONFIG_250KBITS(); 
    
    if (twai_driver_install(&g_config, &t_config, &f_config_bms) == ESP_OK) {
        twai_start();
        ESP_LOGI(TAG, "Driver Started with Hardware Filter (Target ID: 0x%06X).", ID_BMS_RX);
    } else {
        ESP_LOGE(TAG, "Failed to install TWAI driver");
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

// --- COMMAND HELPERS ---
void send_start_cmd() {
    uint8_t data[8] = {0x69, 0x32, 0, 0, 0, 0, 0, 0};
    ESP_LOGI(TAG, ">> TX START");
    send_frame(ID_START_TX, data);
}

void send_size() {
    uint8_t data[8] = {0};
    data[0] = firmware_len & 0xFF;
    data[1] = firmware_len >> 8;
    ESP_LOGI(TAG, ">> TX SIZE");
    send_frame(ID_SIZE_TX, data);
}

void send_start_handshake() {
    uint8_t data[8] = {0x01, 0, 0, 0, 0, 0, 0, 0};
    ESP_LOGI(TAG, ">> TX HANDSHAKE");
    send_frame(ID_HANDSHAKE_TX, data);
}

void send_reset_bms() {
    uint8_t data[8] = {0x11, 0, 0, 0, 0, 0, 0, 0};
    ESP_LOGI(TAG, ">> TX RESET (Response to 0xFF)");
    send_frame(ID_HANDSHAKE_TX, data);
}

static int recieve_twai_sum() {
    twai_message_t rx_msg;
    if (twai_receive(&rx_msg, pdMS_TO_TICKS(50)) == ESP_OK) { 
        int sum = 0;
        for(int i=0; i<8; i++) sum += rx_msg.data[i];
        
        ESP_LOGI(TAG, "<< RX [0x%06lX] Sum: %d", rx_msg.identifier, sum);

        if (rx_msg.identifier == ID_BMS_RX) {
            
            // --- [UPDATED LOGIC] Handle 02 -> (05 OR 01) ---
            
            // Case A: We are currently "holding breath" after seeing 02
            if (waiting_for_confirmation) {
                
                if (sum == 40) { 
                    // Got 05 (40) -> VERIFIED SUCCESS
                    bms_status_code = 40; 
                    waiting_for_confirmation = false; 
                    ESP_LOGI(TAG, ">> Flash Verified (05)");
                } 
                else if (sum == 8) { 
                    // Got 01 (8) -> SAFE / IGNORE
                    // Do NOT set status to 40 (Success).
                    // Do NOT set status to 50 (Error).
                    // Just reset the flag and pretend nothing happened.
                    waiting_for_confirmation = false;
                    bms_status_code = 0; // Clear the "Wait" status so UI relaxes
                    ESP_LOGI(TAG, ">> Safe Signal (01) - Ignoring Error Check");
                }
                else if (sum != 0) { 
                    // Got something else -> ERROR
                    bms_status_code = 50; 
                    waiting_for_confirmation = false;
                    ESP_LOGE(TAG, ">> Flash Verification FAILED (Got %d)", sum);
                }
            }
            
            // Case B: New sequence start
            else {
                if (sum == 16) { 
                    // Saw 02. Ambiguous. Start waiting.
                    bms_status_code = 16;
                    waiting_for_confirmation = true; 
                }
                else if (sum == 72) { bms_status_code = 72; }  // 09 (Backup Error)
                else if (sum == 128) { bms_status_code = 128; } // 10 (Success)
            }
        }
        
        return sum;
    }
    return 0;
}

// --- LOGIC ---

void run_flashing_loop() {
    ESP_LOGI(TAG, "--- ENTERING FLASH MODE ---");
    strcpy(ota_status_msg, "Flashing...");
    ota_sent_bytes = 0;

    while (ota_sent_bytes < firmware_len) {
        
        // 1. Wait for Request
        int timeout = 0;
        if (ota_sent_bytes > 0) {
            while (recieve_twai_sum() != SUM_REQ_MSG) {
                // [FIX] Break instantly if Flash Error (50) or Backup Error (72) detected
                if (bms_status_code == 50 || bms_status_code == 72) return;

                timeout++;
                if(timeout > 200) { 
                     ESP_LOGW(TAG, "Waiting for Request (0x88)...");
                     timeout = 0;
                }
                if(!SYSTEM_IS_BUSY) return; 
            }
        }

        // 2. Send 2 Frames
        for (int i = 0; i < 2; i++) {
            if (ota_sent_bytes >= firmware_len) break;

            uint8_t chunk[8] = {0};
            int rem = firmware_len - ota_sent_bytes;
            int len = (rem > 6) ? 6 : rem;

            chunk[0] = firmware_buffer[ota_sent_bytes];
            chunk[1] = firmware_buffer[ota_sent_bytes+1];
            chunk[2] = firmware_buffer[ota_sent_bytes+2];
            chunk[3] = firmware_buffer[ota_sent_bytes+3];
            chunk[4] = firmware_buffer[ota_sent_bytes+4];
            chunk[5] = firmware_buffer[ota_sent_bytes+5];

            uint16_t crc = calcrc(chunk, 6);
            chunk[6] = crc & 0xFF; 
            chunk[7] = crc >> 8;

            send_frame(ID_DATA_TX, chunk); 
            ota_sent_bytes += len;
            vTaskDelay(pdMS_TO_TICKS(2));
        }
        ESP_LOGI(TAG, "Progress: %ld / %d", ota_sent_bytes, firmware_len);

        // 3. Wait for Ack
        timeout = 0;
        while (1) {
             int s = recieve_twai_sum();
             
             // [FIX] Break instantly if Error detected
             if (bms_status_code == 50 || bms_status_code == 72) return;
             
             if (s == SUM_CMP_MSG) break; 
             
             if (s == SUM_COMPLETE) {
                 ota_sent_bytes = firmware_len; 
                 break;
             }

             timeout++;
             if(timeout > 200) { timeout = 0; }
        }
    }
    ESP_LOGI(TAG, "✅ FLASHING LOOP COMPLETE");
}

void ota_task(void *arg) {
    init_twai();
    strcpy(ota_status_msg, "Initializing...");
    bms_status_code = 0; 
    waiting_for_confirmation = false; 
    
    bool flash_done = false;

    ESP_LOGI(TAG, "Blind Init Sequence...");
    vTaskDelay(pdMS_TO_TICKS(5000));
    send_start_cmd();
    send_size();
    send_start_handshake();

    ESP_LOGI(TAG, "Waiting for BMS Response...");
    
    int sum = 0;
    while (SYSTEM_IS_BUSY) {
        sum = recieve_twai_sum();

        if (sum == SUM_HANDSHAKE && !flash_done) {
            send_reset_bms();
            while(recieve_twai_sum() != SUM_START) {
                if(!SYSTEM_IS_BUSY) break;
                vTaskDelay(pdMS_TO_TICKS(1)); 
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
        
        // [NEW] Exit Logic
        if (bms_status_code == 128) {
            strcpy(ota_status_msg, "Success!");
            break; 
        }
        if (bms_status_code == 50 || bms_status_code == 72) {
            strcpy(ota_status_msg, "Error!");
            break;
        }

        vTaskDelay(pdMS_TO_TICKS(1));
    }

    twai_stop();
    twai_driver_uninstall();
    if (firmware_buffer) { free(firmware_buffer); firmware_buffer = NULL; }
    SYSTEM_IS_BUSY = false;
    vTaskDelete(NULL);
}

esp_err_t start_can_update_task(void) {
    xTaskCreate(ota_task, "ota_can_task", 4096, NULL, 5, NULL);
    return ESP_OK;
}