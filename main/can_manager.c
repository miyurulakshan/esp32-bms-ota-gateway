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
// Gap between the two data frames of one chunk. This is the only pacing the
// BMS actually needs (time to drain its RX mailbox before the next frame).
// Was 10 ms. If the BMS starts missing frames / retrying, raise it back.
#define DELAY_BETWEEN_FRAMES_MS  5

// --- IDS ---
#define ID_HANDSHAKE_TX 0x017B84
#define ID_START_TX     0x027B84
#define ID_SIZE_TX      0x037B84
#define ID_DATA_TX      0x047B84
#define ID_BMS_RX       0x067B84 

#define ID_MON_1        0x032
#define ID_MON_2        0x069
#define ID_MON_3        0x35
#define ID_MON_EVCU    0x031
#define ID_MON_CHIL_RX 0x248
#define ID_MON_CHIL_TX 0x238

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

// Shared Variables
uint8_t data_0x32[8] = {0};
uint8_t data_0x69[8] = {0};
uint8_t data_0x70[8] = {0};
uint8_t data_0x31[8] = {0};
uint8_t data_0x248[8] = {0};
uint8_t data_0x238[8] = {0};

volatile uint32_t last_tick_32 = 0;
volatile uint32_t last_tick_69 = 0;
volatile uint32_t last_tick_70 = 0;
volatile uint32_t last_tick_31 = 0;
volatile uint32_t last_tick_248 = 0;
volatile uint32_t last_tick_238 = 0;

EepromData g_eeprom_data = {0};

// --- DRIVER MANAGEMENT ---

void stop_can_driver(void) {
    if (monitor_task_handle != NULL) {
        vTaskDelete(monitor_task_handle);
        monitor_task_handle = NULL;
    }
    twai_stop();
    twai_driver_uninstall();
}

// 1. MONITOR MODE (Updated: Multiplexed Parsing for 0x32)
void monitor_task(void *arg) {
    while (1) {
        twai_message_t rx_msg;
        if (twai_receive(&rx_msg, pdMS_TO_TICKS(100)) == ESP_OK) {
            
            // [CRITICAL SAFETY] Pause analysis if system is flashing
            if (SYSTEM_IS_BUSY) continue;

            // --- Handle ID 0x32 (Normal Data - MULTIPLEXED) ---
            if (rx_msg.identifier == ID_MON_1) {
                memcpy(data_0x32, rx_msg.data, 8);
                last_tick_32 = xTaskGetTickCount(); 
                
                // Only parse if we are in Normal Mode
                if (current_view_mode == VIEW_NORMAL) {
                    uint8_t *d = rx_msg.data;
                    uint8_t index = d[0]; // Byte 0 is Case Number (0-3)

                    switch (index) {
                        case 0:
                            // [Byte 1] fixSetG (Error)
                            g_normal_data.error_status = d[1];
                            // [Byte 2] Op Mode
                            g_normal_data.op_mode = d[2];
                            // [Bytes 3-4] Lowest Cell Voltage (Little Endian)
                            g_normal_data.min_cell_v = d[3] | (d[4] << 8);
                            // [Bytes 5-6] Highest Cell Voltage (Little Endian)
                            g_normal_data.max_cell_v = d[5] | (d[6] << 8);
                            // [Byte 7] Max Temp
                            g_normal_data.max_temp = (int8_t)d[7];
                            break;

                        case 1:
                            // [Byte 1] fixSetG (Error)
                            g_normal_data.error_status = d[1];
                            // [Bytes 2-3] Time to 80% (Hrs, Mins)
                            g_normal_data.time_to_80 = (d[2] * 60) + d[3];
                            
                            // [Byte 4] is 130 (Marker)
                            
                            // [Byte 5] fixSetChrg (Charge Error)
                            g_normal_data.charge_error = d[5];

                            // [Bytes 6-7] Total Pack Voltage
                            g_normal_data.pack_voltage = d[6] | (d[7] << 8);
                            break;

                        case 2:
                            // [Byte 1] fixSetG (Error)
                            g_normal_data.error_status = d[1];
                            // [Bytes 2-3] Time to 100% (Hrs, Mins)
                            g_normal_data.time_to_100 = (d[2] * 60) + d[3];
                            // [Bytes 4-5] Current (Axx)
                            g_normal_data.current = (int16_t)(d[4] | (d[5] << 8));
                            // [Byte 6] SOC, [Byte 7] SOH
                            g_normal_data.soc = d[6];
                            g_normal_data.soh = d[7];
                            break;

                        case 3:
                            // [Byte 1] fixSetG (Error)
                            g_normal_data.error_status = d[1];
                            g_normal_data.current_moving_avg = (int16_t)(d[2] | (d[3] << 8));
                            // [Bytes 4-7] Coulomb Count (UInt32 Little Endian)
                            g_normal_data.coulomb_count = d[4] | (d[5] << 8) | (d[6] << 16) | (d[7] << 24);
                            break;
                    }
                }
            }
            
            // --- Handle ID 0x69 (Debug & Charge Data Source) ---
            else if (rx_msg.identifier == ID_MON_2) {
                
                memcpy(data_0x69, rx_msg.data, 8);
                last_tick_69 = xTaskGetTickCount();

                uint8_t *d = rx_msg.data;
                uint8_t index = d[0]; 

                switch (current_view_mode) {
                    
                    case VIEW_NORMAL:
                        // Logic moved to ID 0x32 block above.
                        break;

                    // --- MODE B: DEBUG DATA ---
                    case VIEW_DEBUG:
                        switch (index) {
                            case 0: // IC0 Cells 0-2
                                g_debug_data.cells[0] = d[1] | (d[2] << 8);
                                g_debug_data.cells[1] = d[3] | (d[4] << 8);
                                g_debug_data.cells[2] = d[5] | (d[6] << 8);
                                g_debug_data.temps[0] = (int8_t)d[7];
                                break;
                            case 1: // IC0 Cells 3-5
                                g_debug_data.cells[3] = d[1] | (d[2] << 8);
                                g_debug_data.cells[4] = d[3] | (d[4] << 8);
                                g_debug_data.cells[5] = d[5] | (d[6] << 8);
                                g_debug_data.temps[1] = (int8_t)d[7];
                                break;
                            case 2: // IC0 Cells 6-8
                                g_debug_data.cells[6] = d[1] | (d[2] << 8);
                                g_debug_data.cells[7] = d[3] | (d[4] << 8);
                                g_debug_data.cells[8] = d[5] | (d[6] << 8);
                                g_debug_data.temps[2] = (int8_t)d[7];
                                break;
                            case 3: // IC0 Cells 9-11
                                g_debug_data.cells[9]  = d[1] | (d[2] << 8);
                                g_debug_data.cells[10] = d[3] | (d[4] << 8);
                                g_debug_data.cells[11] = d[5] | (d[6] << 8);
                                g_debug_data.temps[3]  = (int8_t)d[7]; 
                                break;
                            case 4: // IC1 Cells 0-2
                                g_debug_data.cells[12] = d[1] | (d[2] << 8);
                                g_debug_data.cells[13] = d[3] | (d[4] << 8);
                                g_debug_data.cells[14] = d[5] | (d[6] << 8);
                                g_debug_data.temps[4]  = (int8_t)d[7]; 
                                break;
                            case 5: // IC1 Cells 3-5
                                g_debug_data.cells[15] = d[1] | (d[2] << 8);
                                g_debug_data.cells[16] = d[3] | (d[4] << 8);
                                g_debug_data.cells[17] = d[5] | (d[6] << 8);
                                g_debug_data.temps[5]  = (int8_t)d[7]; 
                                break;
                            case 6: // IC1 Cells 6-8
                                g_debug_data.cells[18] = d[1] | (d[2] << 8);
                                g_debug_data.cells[19] = d[3] | (d[4] << 8);
                                g_debug_data.cells[20] = d[5] | (d[6] << 8);
                                break;
                            case 7: // IC1 Cells 9-10
                                g_debug_data.cells[21] = d[1] | (d[2] << 8);
                                g_debug_data.cells[22] = d[3] | (d[4] << 8);
                                break;
                        }
                        break;

                    // --- MODE C: CHARGE ENERGY ---
                    case VIEW_CHARGE:
                        memcpy(&g_charge_data.charge_energy, &d[0], 4);
                        memcpy(&g_charge_data.acc_charge_energy, &d[4], 4);
                        break;
                }
            }

            // --- Handle ID 0x070 (EEPROM Debug Data) ---
            // --- Handle ID 0x070 (EEPROM Debug Data) ---
            else if (rx_msg.identifier == ID_MON_3) {
                memcpy(data_0x70, rx_msg.data, 8);
                last_tick_70 = xTaskGetTickCount();

                // ALWAYS parse this data so it's available for the static card
                uint8_t *d = rx_msg.data;
                uint8_t mux_id = d[0];

                switch (mux_id) {
                    case 0x01: // Capacity
                        g_eeprom_data.nominal_capacity = d[1] | (d[2] << 8) | (d[3] << 16) | (d[4] << 24);
                        g_eeprom_data.capacity_health = d[7];
                        break;
                        
                    case 0x02: // Current Limits
                        g_eeprom_data.chg_limit = d[1] | (d[2] << 8);
                        g_eeprom_data.dsg_limit = d[3] | (d[4] << 8);
                        g_eeprom_data.sc_limit  = d[5] | (d[6] << 8);
                        g_eeprom_data.currents_health = d[7];
                        break;
                        
                    case 0x03: // Firmware Version
                        snprintf(g_eeprom_data.fw_version, sizeof(g_eeprom_data.fw_version), 
                                 "%c%c%c%c %02X %02X %c", 
                                 d[1], d[2], d[3], d[4], d[5], d[6], d[7]);
                        break;
                        
                    case 0x04: // Pack Number
                        snprintf(g_eeprom_data.pack_number, sizeof(g_eeprom_data.pack_number), 
                                 "%c%c%c %02X %02X %02X%02X", 
                                 d[1], d[2], d[3], d[4], d[5], d[6], d[7]);
                        break;
                    case 0x05: // Firmware Update Date
                    // Assumes year is sent as Hex (0x26 = 2026)
                    snprintf(g_eeprom_data.fw_update_date, sizeof(g_eeprom_data.fw_update_date), 
                                "20%02X-%02X-%02X", d[1], d[2], d[3]);
                    break;
                }
            }

            // --- Handle EVCU (0x031) ---
            else if (rx_msg.identifier == ID_MON_EVCU) {
                memcpy(data_0x31, rx_msg.data, 8);
                last_tick_31 = xTaskGetTickCount();
            }
            // --- Handle Chiller Rx (0x248) ---
            else if (rx_msg.identifier == ID_MON_CHIL_RX) {
                memcpy(data_0x248, rx_msg.data, 8);
                last_tick_248 = xTaskGetTickCount();
            }
            // --- Handle Chiller Tx (0x238) ---
            else if (rx_msg.identifier == ID_MON_CHIL_TX) {
                memcpy(data_0x238, rx_msg.data, 8);
                last_tick_238 = xTaskGetTickCount();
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
        xTaskCreatePinnedToCore(monitor_task, "mon_task", 4096, NULL, 5, &monitor_task_handle, 1);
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

// Sleep at least one RTOS tick, even if pdMS_TO_TICKS() truncates to 0 at low
// tick rates (e.g. CONFIG_FREERTOS_HZ = 100). Guarantees the two data frames
// of a chunk are never queued back-to-back with zero gap on the wire.
static void paced_delay_ms(uint32_t ms) {
    TickType_t ticks = pdMS_TO_TICKS(ms);
    vTaskDelay(ticks > 0 ? ticks : 1);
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

static int recieve_twai_sum() {
    twai_message_t rx_msg;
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
        // Wait for request
        if (ota_sent_bytes > 0) {
            while (1) {
                int s = recieve_twai_sum();
                if (s == SUM_REQ_MSG) break; 
                if (bms_status_code == 50 || bms_status_code == 72) return;
                if (!SYSTEM_IS_BUSY) return;
            }
        }

        int attempts = 0;
        bool chunk_complete = false;
        const int MAX_ATTEMPTS = 4;
        uint32_t current_chunk_sent = 0;

        while (attempts < MAX_ATTEMPTS && !chunk_complete) {
            attempts++;
            uint32_t temp_idx = ota_sent_bytes; 
            
            for (int i = 0; i < 2; i++) {
                if (temp_idx >= firmware_len) break;

                // Pace only BETWEEN the two frames. The old trailing delay
                // after the last frame (and the pre-ack settle delay) added
                // no safety: the TWAI driver queues RX frames in the
                // background, so we can start listening for the ack
                // immediately without ever missing it.
                if (i > 0) paced_delay_ms(DELAY_BETWEEN_FRAMES_MS);

                uint8_t chunk[8] = {0};
                int rem = firmware_len - temp_idx;
                int len = (rem > 6) ? 6 : rem;

                // Copy only the bytes that exist; the = {0} init pads the
                // final partial frame with 0x00 instead of reading past the
                // end of firmware_buffer (previous code read temp_idx+1..+5
                // unconditionally).
                memcpy(chunk, &firmware_buffer[temp_idx], len);

                uint16_t crc = calcrc(chunk, 6);
                chunk[6] = crc & 0xFF; 
                chunk[7] = crc >> 8;

                send_frame(ID_DATA_TX, chunk); 
                temp_idx += len;
            }

            current_chunk_sent = temp_idx - ota_sent_bytes;

            for (int wait = 0; wait < 4; wait++) {
                 int s = recieve_twai_sum();
                 if (s == SUM_CMP_MSG) { chunk_complete = true; break; }
                 if (s == SUM_COMPLETE) { chunk_complete = true; ota_sent_bytes = firmware_len; break; }

                 if (bms_status_code == 50 || bms_status_code == 72) return;
                 if (!SYSTEM_IS_BUSY) return;
            }
        }
        
        if (!chunk_complete) {
             ESP_LOGE(TAG, "Retries exhausted. Waiting indefinitely...");
             while (1) {
                 int s = recieve_twai_sum();
                 if (s == SUM_CMP_MSG) { chunk_complete = true; break; }
                 if (s == SUM_COMPLETE) { chunk_complete = true; ota_sent_bytes = firmware_len; break; }

                 if (bms_status_code == 50 || bms_status_code == 72) return;
                 if (!SYSTEM_IS_BUSY) return;
            }
        }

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

esp_err_t send_custom_can(uint32_t id, bool is_extended, uint8_t *data, uint8_t len) {
    if (len > 8) return ESP_ERR_INVALID_ARG;
    twai_message_t tx_msg = {0};
    tx_msg.extd = is_extended ? 1 : 0;
    tx_msg.identifier = id;
    tx_msg.data_length_code = len;
    if (len > 0 && data != NULL) memcpy(tx_msg.data, data, len);
    return twai_transmit(&tx_msg, pdMS_TO_TICKS(100));
}