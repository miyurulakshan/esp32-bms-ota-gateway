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

static const char *TAG = "WEB";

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
    char resp[150];
    snprintf(resp, 150, "{\"busy\": %s, \"status\": \"%s\", \"sent\": %ld, \"total\": %ld, \"code\": %d}",
             SYSTEM_IS_BUSY ? "true" : "false", ota_status_msg, ota_sent_bytes, ota_total_size, bms_status_code);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, resp, strlen(resp));
    return ESP_OK;
}

static esp_err_t data_get_handler(httpd_req_t *req) {
    char str32[40];
    char str69[40];
    
    uint32_t now = xTaskGetTickCount();
    
    // Check Age for ID 32 (Timeout 3 seconds)
    if ((now - last_tick_32) < pdMS_TO_TICKS(3000)) {
        snprintf(str32, 40, "%02X %02X %02X %02X %02X %02X %02X %02X", 
            data_0x32[0], data_0x32[1], data_0x32[2], data_0x32[3], 
            data_0x32[4], data_0x32[5], data_0x32[6], data_0x32[7]);
    } else {
        strcpy(str32, "-- -- -- -- -- -- -- --");
    }

    // Check Age for ID 69 (Timeout 3 seconds)
    if ((now - last_tick_69) < pdMS_TO_TICKS(3000)) {
        snprintf(str69, 40, "%02X %02X %02X %02X %02X %02X %02X %02X", 
            data_0x69[0], data_0x69[1], data_0x69[2], data_0x69[3], 
            data_0x69[4], data_0x69[5], data_0x69[6], data_0x69[7]);
    } else {
        strcpy(str69, "-- -- -- -- -- -- -- --");
    }
    
    char resp[200];
    snprintf(resp, 200, "{\"id32\": \"%s\", \"id69\": \"%s\"}", str32, str69);
    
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

// [NEW] Custom CAN Handler - The only necessary addition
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

        // [NEW] Custom CAN URI Registration
        httpd_uri_t uri_send_can = { .uri = "/api/send_can", .method = HTTP_POST, .handler = send_can_post_handler };
        httpd_register_uri_handler(server, &uri_send_can);
    }
    return server;
}