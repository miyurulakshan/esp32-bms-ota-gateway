/* file: bms_data.h */
#ifndef BMS_DATA_H
#define BMS_DATA_H

#include <stdint.h>

// --- ENUMS ---
typedef enum {
    VIEW_NORMAL = 0,
    VIEW_DEBUG  = 1,
    VIEW_CHARGE = 2
} ViewMode;

// --- STRUCTS ---

// 1. Normal Mode Data (Aggregated from Cases 0, 1, 2, 3)
typedef struct {
    uint16_t pack_voltage;      // Case 1
    int16_t  current;           // Case 2
    uint8_t  soc;               // Case 2
    uint8_t  soh;               // Case 2
    uint16_t min_cell_v;        // Case 0
    uint16_t max_cell_v;        // Case 0
    int8_t   max_temp;          // Case 0

    int16_t  current_moving_avg; // Case 3
    
    // [NEW] Coulomb Count from Case 3 (Bytes 4-7)
    uint32_t coulomb_count; 

    // Times calculated as (Hours * 60) + Minutes
    uint16_t time_to_80;        // Case 1
    uint16_t time_to_100;       // Case 2
    
    uint8_t  op_mode;           // Case 0
    uint8_t  error_status;      // Case 0,1,2,3 
    
    uint8_t  charge_error;      // Case 1
} NormalData;

// 2. Debug Mode Data (24 Cells, 6 Temps)
typedef struct {
    uint16_t cells[24];         // Mapped from Indices 0-8 (IC0 and IC1)
    int8_t   temps[6];          // Mapped from Indices 0-5
} DebugData;

// 3. Charge Energy Data (32-bit Counters)
typedef struct {
    uint32_t charge_energy;     // Bytes 0-3
    uint32_t acc_charge_energy; // Bytes 4-7
} ChargeData;

#endif // BMS_DATA_H