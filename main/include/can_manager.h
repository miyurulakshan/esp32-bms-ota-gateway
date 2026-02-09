/* file: can_manager.h */
#ifndef CAN_MANAGER_H
#define CAN_MANAGER_H

#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>

// Starts the FreeRTOS task that handles the CAN update (Flash Mode)
// Returns ESP_OK if started successfully
esp_err_t start_can_update_task(void);

// Starts the CAN driver in Monitor Mode (Listens for 0x32 and 0x64 only)
void start_can_monitor_mode(void);

// Helper to stop driver manually if needed
void stop_can_driver(void);

// [NEW] Sends a custom CAN message (Thread-safe with Monitor Mode)
esp_err_t send_custom_can(uint32_t id, bool is_extended, uint8_t *data, uint8_t len);

#endif // CAN_MANAGER_H



