/* file: app_shared.h */
#ifndef APP_SHARED_H
#define APP_SHARED_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "bms_data.h" // [NEW] Include the structs

// --- EXISTING GLOBALS ---
extern volatile bool SYSTEM_IS_BUSY;
extern uint8_t *firmware_buffer;
extern size_t firmware_len;
extern volatile uint32_t ota_total_size;
extern volatile uint32_t ota_sent_bytes;
extern char ota_status_msg[32];
extern volatile int bms_status_code; 
extern uint8_t data_0x70[8];
extern volatile uint32_t last_tick_70;

extern uint8_t data_0x32[8];
extern uint8_t data_0x69[8];
extern uint8_t data_0x31[8];
extern uint8_t data_0x248[8];
extern uint8_t data_0x238[8];

extern volatile uint32_t last_tick_32; 
extern volatile uint32_t last_tick_69; 
extern volatile uint32_t last_tick_31;
extern volatile uint32_t last_tick_248;
extern volatile uint32_t last_tick_238;

// --- [NEW] PARSED DATA GLOBALS ---
// These hold the "Sorted" data ready for the web interface
extern NormalData g_normal_data;
extern DebugData  g_debug_data;
extern ChargeData g_charge_data;
extern EepromData g_eeprom_data;

// The Mode Selector (Controlled by Web, Read by CAN)
extern volatile ViewMode current_view_mode;

#endif // APP_SHARED_H