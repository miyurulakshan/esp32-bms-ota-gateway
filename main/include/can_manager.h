/* file: can_manager.h */
#ifndef CAN_MANAGER_H
#define CAN_MANAGER_H

#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>

// Starts the FreeRTOS task that handles the CAN update (Flash Mode)
// Returns ESP_OK if started successfully
esp_err_t start_can_update_task(void);

// Starts the CAN driver in Monitor Mode at the currently selected bitrate.
// [CHANGED] Now returns an error instead of failing silently.
esp_err_t start_can_monitor_mode(void);

// Stops the monitor task and uninstalls the TWAI driver.
// [CHANGED] Now returns an error instead of failing silently.
esp_err_t stop_can_driver(void);

// [NEW] Sends a custom CAN message (Thread-safe with Monitor Mode)
esp_err_t send_custom_can(uint32_t id, bool is_extended, uint8_t *data, uint8_t len);

// --- [NEW] BITRATE SELECTION (250k / 500k) ---
// Currently active bus bitrate in bit/s.
uint32_t get_can_bitrate(void);

// Changes the bus bitrate and re-installs the TWAI driver in Monitor Mode.
// Accepts 250000 or 500000 only.
//   ESP_ERR_INVALID_ARG   -> unsupported bitrate
//   ESP_ERR_INVALID_STATE -> a flash session is in progress
esp_err_t set_can_bitrate(uint32_t bitrate);

// --- [NEW] BUS HEALTH ---
// Snapshot of what the TWAI controller is really doing. This is how the UI
// tells a working bus apart from a bitrate mismatch: at the wrong bitrate
// nothing decodes, bus_err climbs every frame and running goes false.
typedef struct {
    bool     installed;   // driver currently installed
    bool     running;     // controller in TWAI_STATE_RUNNING
    int      state;       // 0=stopped 1=running 2=bus-off 3=recovering
    uint32_t bitrate;     // bit/s actually configured in the peripheral
    uint32_t bus_err;     // bus_error_count (stuffing/CRC/form errors)
    uint32_t rx_err;      // rx error counter
    uint32_t tx_err;      // tx error counter
} CanHealth;

void get_can_health(CanHealth *out);

#endif // CAN_MANAGER_H