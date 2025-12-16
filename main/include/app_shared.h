/* file: app_shared.h */
#ifndef APP_SHARED_H
#define APP_SHARED_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

// --- SHARED GLOBALS ---

// Flag to prevent uploading while flashing
extern volatile bool SYSTEM_IS_BUSY;

// Pointer to the firmware data in RAM (Heap)
extern uint8_t *firmware_buffer;

// Length of the firmware data
extern size_t firmware_len;

// Total size for progress tracking
extern volatile uint32_t ota_total_size;

// How many bytes currently sent over CAN
extern volatile uint32_t ota_sent_bytes;

// Status message to display on Web UI
extern char ota_status_msg[32];

// [NEW] Shared Status Code for Stepper UI (16=Wait, 40=Backup, 128=Success)
extern volatile int bms_status_code; 

#endif // APP_SHARED_H