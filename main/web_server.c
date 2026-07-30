/* file: web_server.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_http_server.h"
#include "cJSON.h"
#include "mbedtls/sha256.h"
#include "freertos/FreeRTOS.h" 
#include "freertos/task.h"

#include "app_shared.h" 
#include "web_page.h"     
#include "can_manager.h"
#include "bms_data.h" 

static const char *TAG = "WEB";

// --- GLOBALS ---
NormalData g_normal_data = {0};
DebugData  g_debug_data  = {0};
ChargeData g_charge_data = {0};
volatile ViewMode current_view_mode = VIEW_NORMAL;

volatile bool SYSTEM_IS_BUSY = false;
uint8_t *firmware_buffer = NULL;
size_t firmware_len = 0;
volatile uint32_t ota_total_size = 0;
volatile uint32_t ota_sent_bytes = 0;
char ota_status_msg[32] = "Idle";
volatile int bms_status_code = 0;

uint8_t hex2int(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10; 
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return 0;
}

static esp_err_t root_get_handler(httpd_req_t *req) {
    httpd_resp_send(req, index_html, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t upload_post_handler(httpd_req_t *req) {
    if (SYSTEM_IS_BUSY) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    char header_hash[65] = {0};
    if (httpd_req_get_hdr_value_str(req, "X-Payload-SHA256", header_hash, sizeof(header_hash)) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing Hash Header");
        return ESP_FAIL;
    }

    int total_len = req->content_len;
    int cur_len = 0;
    int received = 0;
    size_t binary_size = (total_len / 2) + 1; 

    if (firmware_buffer) free(firmware_buffer);
    firmware_buffer = malloc(binary_size);
    
    if (!firmware_buffer) {
        ESP_LOGE(TAG, "Failed to allocate %d bytes", binary_size);
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    char *chunk = malloc(1024);
    if (!chunk) {
        free(firmware_buffer);
        return ESP_FAIL;
    }

    size_t binary_idx = 0;
    char high_nibble = 0;
    bool have_high = false;

    while (cur_len < total_len) {
        received = httpd_req_recv(req, chunk, 1024);
        if (received <= 0) break;

        for (int i = 0; i < received; i++) {
            char c = chunk[i];
            if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f'))) continue;

            if (!have_high) {
                high_nibble = hex2int(c);
                have_high = true;
            } else {
                uint8_t low_nibble = hex2int(c);
                firmware_buffer[binary_idx++] = (high_nibble << 4) | low_nibble;
                have_high = false;
            }
        }
        cur_len += received;
    }
    free(chunk);

    firmware_len = binary_idx;
    ota_total_size = firmware_len;
    ota_sent_bytes = 0; 
    bms_status_code = 0; 
    
    ESP_LOGI(TAG, "Firmware Loaded into RAM. Size: %d bytes", firmware_len);

    unsigned char local_hash_bin[32];
    mbedtls_sha256(firmware_buffer, firmware_len, local_hash_bin, 0);
    
    char local_hash_str[65];
    for (int i = 0; i < 32; i++) sprintf(&local_hash_str[i * 2], "%02x", local_hash_bin[i]);

    if (strcasecmp(header_hash, local_hash_str) == 0) {
        char resp[64];
        snprintf(resp, 64, "{\"status\": \"success\", \"size\": %d}", firmware_len);
        httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req, resp, strlen(resp));
        return ESP_OK;
    } else {
        free(firmware_buffer);
        firmware_buffer = NULL;
        firmware_len = 0;
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Hash Mismatch");
        return ESP_FAIL;
    }
}

static esp_err_t flash_post_handler(httpd_req_t *req) {
    if (!firmware_buffer || firmware_len == 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "No Firmware");
        return ESP_FAIL;
    }

    if (SYSTEM_IS_BUSY) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Busy");
        return ESP_FAIL;
    }

    SYSTEM_IS_BUSY = true;
    start_can_update_task(); 

    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, "{\"status\": \"started\"}", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t status_get_handler(httpd_req_t *req) {
    char resp[200];
    snprintf(resp, sizeof(resp),
             "{\"busy\": %s, \"status\": \"%s\", \"sent\": %ld, \"total\": %ld, \"code\": %d, \"baud\": %lu}",
             SYSTEM_IS_BUSY ? "true" : "false", ota_status_msg, ota_sent_bytes, ota_total_size, bms_status_code,
             (unsigned long)get_can_bitrate());
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, resp, strlen(resp));
    return ESP_OK;
}

static esp_err_t data_get_handler(httpd_req_t *req) {
    // 1. Prepare Raw Strings (Card 1)
    char str32[40];
    char str69[40];
    char str70[40];
    char str31[40]; 
    char str248[40]; 
    char str238[40];

    uint32_t now = xTaskGetTickCount();
    
    if ((now - last_tick_32) < pdMS_TO_TICKS(3000)) {
        snprintf(str32, 40, "%02X %02X %02X %02X %02X %02X %02X %02X", 
            data_0x32[0], data_0x32[1], data_0x32[2], data_0x32[3], 
            data_0x32[4], data_0x32[5], data_0x32[6], data_0x32[7]);
    } else {
        strcpy(str32, "-- -- -- -- -- -- -- --");
    }

    if ((now - last_tick_69) < pdMS_TO_TICKS(3000)) {
        snprintf(str69, 40, "%02X %02X %02X %02X %02X %02X %02X %02X", 
            data_0x69[0], data_0x69[1], data_0x69[2], data_0x69[3], 
            data_0x69[4], data_0x69[5], data_0x69[6], data_0x69[7]);
    } else {
        strcpy(str69, "-- -- -- -- -- -- -- --");
    }

    if ((now - last_tick_70) < pdMS_TO_TICKS(3000)) {
        snprintf(str70, 40, "%02X %02X %02X %02X %02X %02X %02X %02X", 
            data_0x70[0], data_0x70[1], data_0x70[2], data_0x70[3], 
            data_0x70[4], data_0x70[5], data_0x70[6], data_0x70[7]);
    } else {
        strcpy(str70, "-- -- -- -- -- -- -- --");
    }
    if ((now - last_tick_31) < pdMS_TO_TICKS(3000)) {
        snprintf(str31, 40, "%02X %02X %02X %02X %02X %02X %02X %02X", data_0x31[0], data_0x31[1], data_0x31[2], data_0x31[3], data_0x31[4], data_0x31[5], data_0x31[6], data_0x31[7]);
    } else strcpy(str31, "-- -- -- -- -- -- -- --");

    if ((now - last_tick_248) < pdMS_TO_TICKS(3000)) {
        snprintf(str248, 40, "%02X %02X %02X %02X %02X %02X %02X %02X", data_0x248[0], data_0x248[1], data_0x248[2], data_0x248[3], data_0x248[4], data_0x248[5], data_0x248[6], data_0x248[7]);
    } else strcpy(str248, "-- -- -- -- -- -- -- --");

    if ((now - last_tick_238) < pdMS_TO_TICKS(3000)) {
        snprintf(str238, 40, "%02X %02X %02X %02X %02X %02X %02X %02X", data_0x238[0], data_0x238[1], data_0x238[2], data_0x238[3], data_0x238[4], data_0x238[5], data_0x238[6], data_0x238[7]);
    } else strcpy(str238, "-- -- -- -- -- -- -- --");

    
    // 2. Build JSON
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "id32", str32);
    cJSON_AddStringToObject(root, "id69", str69);
    cJSON_AddStringToObject(root, "id70", str70);
    cJSON_AddStringToObject(root, "id31", str31);
    cJSON_AddStringToObject(root, "id248", str248);
    cJSON_AddStringToObject(root, "id238", str238);
    
    cJSON_AddNumberToObject(root, "mode", current_view_mode);
    cJSON_AddBoolToObject(root, "busy", SYSTEM_IS_BUSY);

    // [NEW] What the TWAI controller is REALLY doing. The UI re-syncs its
    // dropdown from this every poll, so it can never display a bitrate the
    // peripheral is not clocked at, and a mismatch shows up as rising bus_err.
    CanHealth health;
    get_can_health(&health);
    cJSON *can = cJSON_CreateObject();
    cJSON_AddNumberToObject(can, "baud",    health.bitrate);
    cJSON_AddNumberToObject(can, "state",   health.state);
    cJSON_AddNumberToObject(can, "bus_err", health.bus_err);
    cJSON_AddNumberToObject(can, "rx_err",  health.rx_err);
    cJSON_AddNumberToObject(can, "tx_err",  health.tx_err);
    cJSON_AddBoolToObject(can, "ok", health.installed && health.running);
    cJSON_AddItemToObject(root, "can", can);

    // [NEW] Always send EEPROM data for the static card
    cJSON *eeprom = cJSON_CreateObject();
    cJSON_AddNumberToObject(eeprom, "cap", g_eeprom_data.nominal_capacity);
    cJSON_AddNumberToObject(eeprom, "cap_h", g_eeprom_data.capacity_health);
    cJSON_AddNumberToObject(eeprom, "chg_l", g_eeprom_data.chg_limit);
    cJSON_AddNumberToObject(eeprom, "dsg_l", g_eeprom_data.dsg_limit);
    cJSON_AddNumberToObject(eeprom, "sc_l", g_eeprom_data.sc_limit);
    cJSON_AddNumberToObject(eeprom, "cur_h", g_eeprom_data.currents_health);
    cJSON_AddStringToObject(eeprom, "fw", g_eeprom_data.fw_version);
    cJSON_AddStringToObject(eeprom, "pack", g_eeprom_data.pack_number);
    cJSON_AddStringToObject(eeprom, "upd_date", g_eeprom_data.fw_update_date);
    cJSON_AddItemToObject(root, "eeprom", eeprom);

    if (!SYSTEM_IS_BUSY) {
        if (current_view_mode == VIEW_NORMAL) {
            cJSON *norm = cJSON_CreateObject();
            cJSON_AddNumberToObject(norm, "pack_v", g_normal_data.pack_voltage);
            cJSON_AddNumberToObject(norm, "curr", g_normal_data.current);
            cJSON_AddNumberToObject(norm, "c_avg", g_normal_data.current_moving_avg);
            cJSON_AddNumberToObject(norm, "soc", g_normal_data.soc);
            cJSON_AddNumberToObject(norm, "soh", g_normal_data.soh);
            cJSON_AddNumberToObject(norm, "min_c", g_normal_data.min_cell_v);
            cJSON_AddNumberToObject(norm, "max_c", g_normal_data.max_cell_v);
            cJSON_AddNumberToObject(norm, "max_t", g_normal_data.max_temp);
            cJSON_AddNumberToObject(norm, "t80", g_normal_data.time_to_80);
            cJSON_AddNumberToObject(norm, "t100", g_normal_data.time_to_100);
            cJSON_AddNumberToObject(norm, "op", g_normal_data.op_mode);
            cJSON_AddNumberToObject(norm, "err", g_normal_data.error_status);
            cJSON_AddNumberToObject(norm, "chg_err", g_normal_data.charge_error);
            
            // [NEW] Coulomb Count (Cast to double for JSON safety)
            cJSON_AddNumberToObject(norm, "coulomb", (double)g_normal_data.coulomb_count);

            cJSON_AddItemToObject(root, "norm", norm);
        }
        else if (current_view_mode == VIEW_DEBUG) {
            cJSON *dbg = cJSON_CreateObject();
            
            // Serialize 16-bit Cells
            cJSON *j_cells = cJSON_CreateArray();
            for(int i=0; i<24; i++) {
                cJSON_AddItemToArray(j_cells, cJSON_CreateNumber(g_debug_data.cells[i]));
            }
            cJSON_AddItemToObject(dbg, "cells", j_cells);

            // Serialize 8-bit Temps
            cJSON *j_temps = cJSON_CreateArray();
            for(int i=0; i<6; i++) {
                cJSON_AddItemToArray(j_temps, cJSON_CreateNumber(g_debug_data.temps[i]));
            }
            cJSON_AddItemToObject(dbg, "temps", j_temps);
            cJSON_AddItemToObject(root, "debug", dbg);
        }
        else if (current_view_mode == VIEW_CHARGE) {
            cJSON *chg = cJSON_CreateObject();
            cJSON_AddNumberToObject(chg, "nrg", g_charge_data.charge_energy);
            cJSON_AddNumberToObject(chg, "acc", g_charge_data.acc_charge_energy);
            cJSON_AddItemToObject(root, "chg", chg);
        }
    }

    const char *resp_str = cJSON_PrintUnformatted(root);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, resp_str, strlen(resp_str));
    
    cJSON_Delete(root);
    free((void*)resp_str);
    return ESP_OK;
}

static esp_err_t set_mode_post_handler(httpd_req_t *req) {
    if (SYSTEM_IS_BUSY) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Busy Flashing");
        return ESP_FAIL;
    }

    char buf[100]; 
    int ret = httpd_req_recv(req, buf, sizeof(buf) - 1);
    if (ret <= 0) return ESP_FAIL;
    buf[ret] = '\0';

    cJSON *root = cJSON_Parse(buf);
    if (!root) return ESP_FAIL;

    cJSON *j_mode = cJSON_GetObjectItem(root, "mode");
    if (j_mode) {
        int m = j_mode->valueint;
        if (m >= 0 && m <= 2) {
            current_view_mode = (ViewMode)m;
            memset(&g_normal_data, 0, sizeof(NormalData));
            memset(&g_debug_data, 0, sizeof(DebugData));
            memset(&g_charge_data, 0, sizeof(ChargeData));
            ESP_LOGI(TAG, "Switched to Mode: %d", m);
        }
    }
    cJSON_Delete(root);
    
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, "{\"status\": \"ok\"}", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

// [NEW] POST /api/set_baud  body: {"baud": 250}  or  {"baud": 500000}
static esp_err_t set_baud_post_handler(httpd_req_t *req) {
    if (SYSTEM_IS_BUSY) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Busy Flashing");
        return ESP_FAIL;
    }

    char buf[64];
    int ret = httpd_req_recv(req, buf, sizeof(buf) - 1);
    if (ret <= 0) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Recv Failed");
        return ESP_FAIL;
    }
    buf[ret] = '\0';

    cJSON *root = cJSON_Parse(buf);
    if (!root) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }

    cJSON *j_baud = cJSON_GetObjectItem(root, "baud");
    uint32_t baud = cJSON_IsNumber(j_baud) ? (uint32_t)j_baud->valuedouble : 0;
    cJSON_Delete(root);

    // Accept both kbit/s (250 / 500) and bit/s (250000 / 500000) from the UI
    if (baud == 250 || baud == 500) baud *= 1000;

    esp_err_t res = set_can_bitrate(baud);
    if (res == ESP_ERR_INVALID_ARG) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Unsupported Bitrate");
        return ESP_FAIL;
    }

    // [FIX] Always answer with the bitrate that is ACTUALLY active. On failure
    // set_can_bitrate() has already rolled back, so the UI corrects itself
    // instead of showing a speed the hardware never adopted.
    char resp[96];
    snprintf(resp, sizeof(resp), "{\"status\": \"%s\", \"baud\": %lu}",
             (res == ESP_OK) ? "ok" : "failed", (unsigned long)get_can_bitrate());

    if (res != ESP_OK) {
        ESP_LOGE(TAG, "Bitrate change failed: %s", esp_err_to_name(res));
        httpd_resp_set_type(req, "application/json");
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_send(req, resp, strlen(resp));
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "CAN bitrate switched to %lu bit/s", (unsigned long)get_can_bitrate());
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, resp, strlen(resp));
    return ESP_OK;
}

static esp_err_t reset_post_handler(httpd_req_t *req) {
    if(firmware_buffer) { free(firmware_buffer); firmware_buffer = NULL; }
    firmware_len = 0;
    ota_total_size = 0; 
    ota_sent_bytes = 0; 
    bms_status_code = 0; 
    SYSTEM_IS_BUSY = false;
    strcpy(ota_status_msg, "Idle");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, "{\"status\": \"reset\"}", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t send_can_post_handler(httpd_req_t *req) {
    if (SYSTEM_IS_BUSY) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "System Busy Flashing");
        return ESP_FAIL;
    }

    char buf[256]; 
    int ret = httpd_req_recv(req, buf, sizeof(buf) - 1);
    if (ret <= 0) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Recv Failed");
        return ESP_FAIL;
    }
    buf[ret] = '\0'; 

    cJSON *root = cJSON_Parse(buf);
    if (root == NULL) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }

    cJSON *j_id = cJSON_GetObjectItem(root, "id");
    cJSON *j_ext = cJSON_GetObjectItem(root, "ext");
    cJSON *j_data = cJSON_GetObjectItem(root, "data");

    if (!j_id || !j_data) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing fields");
        return ESP_FAIL;
    }

    uint32_t id = (uint32_t)strtoul(j_id->valuestring, NULL, 16);
    bool is_ext = cJSON_IsTrue(j_ext);
    
    char *hex_str = j_data->valuestring;
    size_t slen = strlen(hex_str);
    uint8_t data_bytes[8] = {0};
    uint8_t len = 0;

    int high_nibble = -1;
    for (int i = 0; i < slen && len < 8; i++) {
        char c = hex_str[i];
        int val = -1;
        if (c >= '0' && c <= '9') val = c - '0';
        else if (c >= 'A' && c <= 'F') val = c - 'A' + 10;
        else if (c >= 'a' && c <= 'f') val = c - 'a' + 10;

        if (val >= 0) {
            if (high_nibble == -1) {
                high_nibble = val;
            } else {
                data_bytes[len++] = (high_nibble << 4) | val;
                high_nibble = -1;
            }
        }
    }

    cJSON_Delete(root);

    esp_err_t res = send_custom_can(id, is_ext, data_bytes, len);

    if (res == ESP_OK) {
        httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req, "{\"status\": \"sent\"}", HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    } else {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "CAN Send Failed");
        return ESP_FAIL;
    }
}

httpd_handle_t start_webserver(void) {
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    httpd_handle_t server = NULL;

    if (httpd_start(&server, &config) == ESP_OK) {
        httpd_uri_t uri_root = { .uri = "/", .method = HTTP_GET, .handler = root_get_handler };
        httpd_register_uri_handler(server, &uri_root);

        httpd_uri_t uri_upload = { .uri = "/api/upload", .method = HTTP_POST, .handler = upload_post_handler };
        httpd_register_uri_handler(server, &uri_upload);

        httpd_uri_t uri_flash = { .uri = "/api/flash", .method = HTTP_POST, .handler = flash_post_handler };
        httpd_register_uri_handler(server, &uri_flash);

        httpd_uri_t uri_status = { .uri = "/api/status", .method = HTTP_GET, .handler = status_get_handler };
        httpd_register_uri_handler(server, &uri_status);

        httpd_uri_t uri_data = { .uri = "/api/data", .method = HTTP_GET, .handler = data_get_handler };
        httpd_register_uri_handler(server, &uri_data);

        httpd_uri_t uri_reset = { .uri = "/api/reset", .method = HTTP_POST, .handler = reset_post_handler };
        httpd_register_uri_handler(server, &uri_reset);

        httpd_uri_t uri_send_can = { .uri = "/api/send_can", .method = HTTP_POST, .handler = send_can_post_handler };
        httpd_register_uri_handler(server, &uri_send_can);
        
        httpd_uri_t uri_set_mode = { .uri = "/api/set_mode", .method = HTTP_POST, .handler = set_mode_post_handler };
        httpd_register_uri_handler(server, &uri_set_mode);

        httpd_uri_t uri_set_baud = { .uri = "/api/set_baud", .method = HTTP_POST, .handler = set_baud_post_handler };
        httpd_register_uri_handler(server, &uri_set_baud);
    }
    return server;
}