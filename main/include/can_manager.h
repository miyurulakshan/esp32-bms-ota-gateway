/* file: can_manager.h */
#ifndef CAN_MANAGER_H
#define CAN_MANAGER_H

#include "esp_err.h"

// Starts the FreeRTOS task that handles the CAN update (Flash Mode)
// Returns ESP_OK if started successfully
esp_err_t start_can_update_task(void);

// [NEW] Starts the CAN driver in Monitor Mode (Listens for 0x32 and 0x64 only)
void start_can_monitor_mode(void);

// Helper to stop driver manually if needed
void stop_can_driver(void);

#endif // CAN_MANAGER_H