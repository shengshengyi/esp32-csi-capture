/*
 * scan_csi - CSI Data Acquisition for ESP32-C6
 * Based on ESP-IDF 5.2
 * Reuses code from csi_recv_router and csi_recv examples
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "lwip/inet.h"
#include "esp_now.h"
// Removed ets_sys.h dependency
#include "esp_timer.h"
#include <time.h>
#include <inttypes.h>
#include "driver/uart.h"


// Communication protocol definitions
#define PROTOCOL_START 0xAA
#define PROTOCOL_END 0x55
#define PROTOCOL_VERSION 0x01

// Command definitions
#define CMD_START_CAPTURE 0x01
#define CMD_STOP_CAPTURE 0x02
#define CMD_ACK 0x03
#define CMD_STATUS 0x04

// System states
typedef enum {
    STATE_WAITING_FOR_START = 0,
    STATE_CAPTURING = 1,
    STATE_STOPPED = 2
} system_state_t;

// Global state
static system_state_t current_state = STATE_WAITING_FOR_START;
static uint32_t csi_data_count = 0;
// Configuration
#define TAG "scan_csi"
#define CSI_CAPTURE_DURATION 60  // 1 minute default
#define TARGET_ROUTER_MAC {0x11, 0x22, 0x33, 0x44, 0x55, 0x66}  // User-configurable target router MAC
#define CSV_HEADER "antenna_id,x_pos,y_pos,z_pos,timestamp,rssi,noise_floor,channel,data\n"

// Debug configuration
#define DEBUG_CSI 1
#define DEBUG_PROTOCOL 1

// Global variables
static const uint8_t target_router_mac[] = TARGET_ROUTER_MAC;
// Removed unused file variable
static time_t capture_start_time;
static bool capture_active = false;

// Use ESP-IDF's standard RX control structure
typedef wifi_pkt_rx_ctrl_t wifi_pkt_rx_ctrl_phy_t;

// Capture timer callback
// UART command receive task
    void uart_command_task(void *pvParameters) {
        char cmd_buffer[32];
        int buffer_index = 0;
        const char *start_cmd = "star";
        const char *stop_cmd = "stop";

        while (1) {
            uint8_t data;
            int len = uart_read_bytes(UART_NUM_0, &data, 1, 20 / portTICK_PERIOD_MS);
            if (len > 0) {
                ESP_LOGI(TAG, "Received raw byte: 0x%02X ('%c')", (unsigned char)data, isprint(data) ? data : '.');
                // Echo received character for debugging
                uart_write_bytes(UART_NUM_0, &data, 1);

                if (data == '\n' || buffer_index >= sizeof(cmd_buffer) - 1) {
                    // Null-terminate the string
                    cmd_buffer[buffer_index] = '\0';
                    ESP_LOGI(TAG, "Received raw command: '%s'", cmd_buffer);

                    // Trim whitespace and newline characters
                    char *trimmed = cmd_buffer;
                    while (isspace((unsigned char)*trimmed)) trimmed++;
                    char *end = trimmed + strlen(trimmed) - 1;
                    while (end > trimmed && isspace((unsigned char)*end)) end--;
                    *(end + 1) = '\0';
                    ESP_LOGI(TAG, "Trimmed command: '%s'", trimmed);

                    // Debug log for received command
                    ESP_LOGI(TAG, "Received command: '%s' (trimmed: '%s')", cmd_buffer, trimmed);
                    // Check for start command
                    if (strcmp(trimmed, start_cmd) == 0) {
                        if (current_state == STATE_WAITING_FOR_START) {
                            current_state = STATE_CAPTURING;
                            ESP_LOGI(TAG, "Received start command. Starting CSI capture...");
                            // Send acknowledgment
                            uart_write_bytes(UART_NUM_0, "ACK:start\n", strlen("ACK:start\n"));
                        }
                    }
                    // Check for stop command
                    else if (strcmp(trimmed, stop_cmd) == 0) {
                        if (current_state == STATE_CAPTURING) {
                            current_state = STATE_STOPPED;
                            ESP_LOGI(TAG, "Received stop command. Stopping CSI capture... Total captured: %" PRIu32, csi_data_count);
                            // Send acknowledgment
                            uart_write_bytes(UART_NUM_0, "ACK:stop\n", strlen("ACK:stop\n"));
                        }
                    }
                    // Unknown command
                    else if (buffer_index > 0) {
                        ESP_LOGW(TAG, "Unknown command: %s", trimmed);
                        uart_write_bytes(UART_NUM_0, "ACK:unknown\n", strlen("ACK:unknown\n"));
                    }

                    // Reset buffer
                    buffer_index = 0;
                } else if (data != '\r') {
                    // Ignore carriage returns, add other characters to buffer with overflow protection
                    if (buffer_index < sizeof(cmd_buffer) - 1) {
                        // Log raw received byte
                        ESP_LOGI(TAG, "Received byte: 0x%02X ('%c')", (unsigned char)data, isprint(data) ? data : '.');
                        cmd_buffer[buffer_index++] = data;
                        // Log raw byte in hex
                        ESP_LOGI(TAG, "Added to buffer: 0x%02X ('%c')", (unsigned char)data, isprint((unsigned char)data) ? data : '.');

                        // Debug log for buffer state
                        char dbg_buf[buffer_index + 1];
                        memcpy(dbg_buf, cmd_buffer, buffer_index);
                        dbg_buf[buffer_index] = '\0';
                        ESP_LOGI(TAG, "Current buffer: '%s' (length: %d)", dbg_buf, buffer_index);

                        // Check if current buffer matches command
                        char temp_buf[buffer_index + 1];
                        memcpy(temp_buf, cmd_buffer, buffer_index);
                        temp_buf[buffer_index] = '\0';
                        // Log entire buffer in hex before trimming
                        ESP_LOGI(TAG, "Raw buffer before trimming (hex):");
                        for (int i=0; i<buffer_index; i++) {
                            ESP_LOGI(TAG, "Buffer byte %d: 0x%02X ('%c')", i, (unsigned char)temp_buf[i], isprint((unsigned char)temp_buf[i]) ? temp_buf[i] : '.');
                        }
                        char *trimmed_temp = temp_buf;
                        // Trim all non-printable characters and whitespace
                        while (*trimmed_temp && (!isprint((unsigned char)*trimmed_temp) || isspace((unsigned char)*trimmed_temp))) {
                            ESP_LOGI(TAG, "Trimming non-printable/whitespace: 0x%02X", (unsigned char)*trimmed_temp);
                            trimmed_temp++;
                        }
                        char *end_temp = trimmed_temp + strlen(trimmed_temp) - 1;
                        // Trim trailing non-printable characters and whitespace
                        while (end_temp > trimmed_temp && (!isprint((unsigned char)*end_temp) || isspace((unsigned char)*end_temp))) {
                            ESP_LOGI(TAG, "Trimming trailing non-printable/whitespace: 0x%02X", (unsigned char)*end_temp);
                            end_temp--;
                        }
                        *(end_temp + 1) = '\0';
                        ESP_LOGI(TAG, "Trimmed buffer: '%s' (original: '%s')", trimmed_temp, temp_buf);
                        // Log each character in hex
                        for (int i = 0; i < strlen(trimmed_temp); i++) {
                            ESP_LOGI(TAG, "Char %d: '%c' (0x%02X)", i, trimmed_temp[i], (unsigned char)trimmed_temp[i]);
                        }
                        // Log command comparison results
                        int cmd_compare = strcmp(trimmed_temp, start_cmd);
                        ESP_LOGI(TAG, "strcmp(trimmed_temp, start_cmd): %d (expected 0)", cmd_compare);
                        if (cmd_compare != 0) {
                            // Log detailed comparison results
                            int min_len = strlen(trimmed_temp) < strlen(start_cmd) ? strlen(trimmed_temp) : strlen(start_cmd);
                            for (int i=0; i<min_len; i++) {
                                if (trimmed_temp[i] != start_cmd[i]) {
                                    ESP_LOGI(TAG, "Mismatch at position %d: '%c' (0x%02X) vs expected '%c' (0x%02X)", 
                                             i, 
                                             trimmed_temp[i], (unsigned char)trimmed_temp[i],
                                             start_cmd[i], (unsigned char)start_cmd[i]);
                                }
                            }
                            if (strlen(trimmed_temp) != strlen(start_cmd)) {
                                ESP_LOGI(TAG, "Length mismatch: received %d, expected %d",
                                         strlen(trimmed_temp), strlen(start_cmd));
                            }
                        ESP_LOGI(TAG, "start_cmd length: %d, trimmed length: %d", strlen(start_cmd), strlen(trimmed_temp));
                        // Log each byte of trimmed command in hex
                        ESP_LOGI(TAG, "Trimmed command bytes (hex):");
                        for (int i=0; i<strlen(trimmed_temp); i++) {
                            ESP_LOGI(TAG, "Byte %d: 0x%02X ('%c')", i, (unsigned char)trimmed_temp[i], isprint((unsigned char)trimmed_temp[i]) ? trimmed_temp[i] : '.');
                        }

                        // Manual comparison to avoid strcmp issues
                        bool is_start = true;
                        bool is_stop = true;
                        int start_len = strlen(start_cmd);
                        int stop_len = strlen(stop_cmd);
                        int trim_len = strlen(trimmed_temp);

                        // Check for start command
                        if (trim_len == start_len) {
                            for (int i=0; i<start_len; i++) {
                                if (trimmed_temp[i] != start_cmd[i]) {
                                    is_start = false;
                                    break;
                                }
                            }
                        } else {
                            is_start = false;
                        }

                        // Check for stop command
                        if (trim_len == stop_len) {
                            for (int i=0; i<stop_len; i++) {
                                if (trimmed_temp[i] != stop_cmd[i]) {
                                    is_stop = false;
                                    break;
                                }
                            }
                        } else {
                            is_stop = false;
                        }

                        if (is_start) {
                            ESP_LOGI(TAG, "Manual comparison matched start command");
                            current_state = STATE_CAPTURING;
                            ESP_LOGI(TAG, "Received start command. Starting CSI capture...");
                            uart_write_bytes(UART_NUM_0, "ACK:start\n", strlen("ACK:start\n"));
                            uart_flush(UART_NUM_0);
                            buffer_index = 0;
                        } else if (is_stop) {
                            ESP_LOGI(TAG, "Manual comparison matched stop command");
                            current_state = STATE_STOPPED;
                            ESP_LOGI(TAG, "Received stop command. Stopping CSI capture... Total captured: %" PRIu32, csi_data_count);
                            uart_write_bytes(UART_NUM_0, "ACK:stop\n", strlen("ACK:stop\n"));
                            uart_flush(UART_NUM_0);
                            buffer_index = 0;
                        } else {
                            ESP_LOGI(TAG, "No command match. start_len=%d, stop_len=%d, trim_len=%d", start_len, stop_len, trim_len);
                        // Log expected vs received bytes
                        ESP_LOGI(TAG, "Expected start command bytes:");
                        for (int i=0; i<start_len; i++) {
                            ESP_LOGI(TAG, "start_cmd[%d]: 0x%02X ('%c')", i, (unsigned char)start_cmd[i], isprint((unsigned char)start_cmd[i]) ? start_cmd[i] : '.');
                        }
                        ESP_LOGI(TAG, "Expected stop command bytes:");
                        for (int i=0; i<stop_len; i++) {
                            ESP_LOGI(TAG, "stop_cmd[%d]: 0x%02X ('%c')", i, (unsigned char)stop_cmd[i], isprint((unsigned char)stop_cmd[i]) ? stop_cmd[i] : '.');
                        }
                        ESP_LOGI(TAG, "Received trimmed command bytes:");
                        for (int i=0; i<trim_len; i++) {
                            ESP_LOGI(TAG, "trimmed[%d]: 0x%02X ('%c')", i, (unsigned char)trimmed_temp[i], isprint((unsigned char)trimmed_temp[i]) ? trimmed_temp[i] : '.');
                        }
                        }

                    } else {
                        // Buffer overflow protection: reset buffer
                        ESP_LOGW(TAG, "UART receive buffer overflow, resetting");
                        buffer_index = 0;
                    }
                }
            }
            vTaskDelay(10 / portTICK_PERIOD_MS);
        }
    }

static void capture_timer_callback(void *arg)
{
    if (capture_active) {
        ESP_LOGI(TAG, "Capture duration reached. Stopping capture.");
        capture_active = false;
        ESP_LOGI(TAG, "CSI data capture completed. Stop serial monitor capture to save CSV file.");
    }
}

// CSI receive callback
static void wifi_csi_rx_cb(void *ctx, wifi_csi_info_t *info)
{
    // Only process CSI data when in capturing state
    if (current_state != STATE_CAPTURING || !info || !info->buf) return;

    csi_data_count++;

    // Filter by target router MAC
    if (memcmp(info->mac, target_router_mac, 6) != 0) return;

    // Get PHY information
    const wifi_pkt_rx_ctrl_t *rx_ctrl = &info->rx_ctrl;

    // Get current timestamp
    time_t current_time = time(NULL);
    char time_str[20];
    strftime(time_str, sizeof(time_str), "%Y%m%d_%H%M%S", localtime(&current_time));

    // Create CSV data buffer
    char csv_buffer[512];
    int csv_len = snprintf(csv_buffer, sizeof(csv_buffer), 
                          "antenna_1_0_0,%s,%d,%d,%d,[",
                          time_str,
                          rx_ctrl->rssi,
                          rx_ctrl->noise_floor,
                          rx_ctrl->channel);

    // Add CSI data array
    for (int i = 0; i < info->len; i++) {
        csv_len += snprintf(&csv_buffer[csv_len], sizeof(csv_buffer) - csv_len, 
                           "%d%s",
                           info->buf[i],
                           (i < info->len - 1) ? "," : "]\n");
    }

    // Protocol wrapper
    uint8_t protocol_buffer[1024];
    int proto_len = 0;

    // Start byte
    protocol_buffer[proto_len++] = PROTOCOL_START;
    protocol_buffer[proto_len++] = PROTOCOL_VERSION;

    // Data length (2 bytes)
    protocol_buffer[proto_len++] = (csv_len >> 8) & 0xFF;
    protocol_buffer[proto_len++] = csv_len & 0xFF;

    // Data payload
    memcpy(&protocol_buffer[proto_len], csv_buffer, csv_len);
    proto_len += csv_len;

    // Checksum
    uint8_t checksum = 0;
    for (int i = 1; i < proto_len; i++) {
        checksum ^= protocol_buffer[i];
    }
    protocol_buffer[proto_len++] = checksum;

    // End byte
    protocol_buffer[proto_len++] = PROTOCOL_END;

    // Send via UART
    esp_err_t ret = uart_write_bytes(UART_NUM_0, (const char*)protocol_buffer, proto_len);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "UART write failed: %s", esp_err_to_name(ret));
    }

    // Debug output
    #if DEBUG_PROTOCOL
    ESP_LOGD(TAG, "Sent protocol frame: start=0x%02X, version=0x%02X, len=%d, checksum=0x%02X, end=0x%02X",
             PROTOCOL_START, PROTOCOL_VERSION, csv_len, checksum, PROTOCOL_END);
    #endif

    // Format CSI data as CSV with prefix and send
    char csi_csv[256];
    int len = snprintf(csi_csv, sizeof(csi_csv), "CSI_DATA:%d,%d,%d,%ld\n",
                      rx_ctrl->rssi,
                      rx_ctrl->channel,
                      info->len,
                      (long)current_time);
    uart_write_bytes(UART_NUM_0, csi_csv, len);

    #if DEBUG_CSI
    ESP_LOGD(TAG, "CSI data sent: %s", csi_csv);
    #endif
}

// Initialize CSI capture
static esp_err_t csi_capture_init(void)
{
    // Initialize UART output for CSV data
    printf("%s", CSV_HEADER);
    ESP_LOGI(TAG, "CSI data capture started. Use serial monitor to capture output and save as CSV.");

    // Configure CSI
    // ESP32-C6 specific CSI configuration matching csi_recv_router implementation
    wifi_csi_config_t csi_config = {
        .enable                 = true,
        .acquire_csi_legacy     = true,
        .acquire_csi_ht20       = true,
        .acquire_csi_ht40       = true,
        .acquire_csi_su         = false,
        .acquire_csi_mu         = false,
        .acquire_csi_dcm        = false,
        .acquire_csi_beamformed = false,
        .acquire_csi_he_stbc    = 2,
        .val_scale_cfg          = false,
        .dump_ack_en            = false,
        .reserved               = false
    };

    esp_err_t ret = esp_wifi_set_csi_config(&csi_config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to set CSI config: %s", esp_err_to_name(ret));
        return ret;
    }
    
    ret = esp_wifi_set_csi_rx_cb(wifi_csi_rx_cb, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to set CSI RX callback: %s", esp_err_to_name(ret));
        return ret;
    }
    
    ret = esp_wifi_set_csi(true);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to enable CSI: %s", esp_err_to_name(ret));
        return ret;
    }

    // Start capture timer
    capture_active = true;
    capture_start_time = time(NULL);
    const esp_timer_create_args_t timer_args = {
        .callback = capture_timer_callback,
        .name = "capture_timer"
    };
    esp_timer_handle_t timer = NULL;
    ret = esp_timer_create(&timer_args, &timer);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to create capture timer: %s", esp_err_to_name(ret));
        capture_active = false;
        return ret;
    }
    
    ret = esp_timer_start_once(timer, CSI_CAPTURE_DURATION * 1000000);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start capture timer: %s", esp_err_to_name(ret));
        capture_active = false;
        esp_timer_delete(timer);
        return ret;
    }

    ESP_LOGI(TAG, "CSI capture started for %d seconds.", CSI_CAPTURE_DURATION);
    return ESP_OK;
}

void app_main(void)
{
    // Initialize NVS
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    // Initialize WiFi in station mode
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "WiFi initialized in station mode");

    // Initialize UART for protocol communication
    const uart_config_t uart_config = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_param_config(UART_NUM_0, &uart_config));
    ESP_ERROR_CHECK(uart_set_pin(UART_NUM_0, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 2048, 2048, 0, NULL, 0));
    ESP_LOGI(TAG, "UART initialized with protocol support");

    // Initialize ESP-NOW for data transmission
    ESP_ERROR_CHECK(esp_now_init());
    esp_now_peer_info_t peer_info = {};
    memcpy(peer_info.peer_addr, target_router_mac, 6);
    peer_info.channel = 1;
    peer_info.encrypt = false;
    ESP_ERROR_CHECK(esp_now_add_peer(&peer_info));
    ESP_LOGI(TAG, "ESP-NOW initialized with target router MAC");
    ESP_LOGI(TAG, "Connected to WiFi router");

    // Start CSI capture with error handling
    esp_err_t ret = csi_capture_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "CSI capture initialization failed: %s", esp_err_to_name(ret));
        ESP_LOGW(TAG, "Entering infinite loop to keep device running...");
    } else {
        ESP_LOGI(TAG, "CSI capture initialized successfully");
        ESP_LOGI(TAG, "Protocol version: 0x%02X, Start byte: 0x%02X, End byte: 0x%02X",
                 PROTOCOL_VERSION, PROTOCOL_START, PROTOCOL_END);
        ESP_LOGI(TAG, "Waiting for target router communication...");
    }

    // Create UART command processing task
    xTaskCreate(uart_command_task,
                "uart_command_task",
                4096,
                NULL,
                5,
                NULL);

    ESP_LOGI(TAG, "System initialized and waiting for start command...");
    ESP_LOGI(TAG, "Protocol version: 0x%02X", PROTOCOL_VERSION);
    ESP_LOGI(TAG, "Waiting for上位机启动并发送开始命令...\n发送格式示例: [0xAA, 0x01, 0x01, 0x00, 0x00, 0x00, 0x01, 0x55]");

    // Keep main task alive
    while (1) {
        // 等待阶段持续打印日志
        if (current_state == STATE_WAITING_FOR_START) {
            ESP_LOGI(TAG, "Waiting for upper machine start command... Current state: %d", current_state);
        }
        // 其他状态保持静默，避免干扰通信
        vTaskDelay(5000 / portTICK_PERIOD_MS);
    }
}