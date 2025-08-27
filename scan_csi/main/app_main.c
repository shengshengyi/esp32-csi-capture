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
static void uart_command_task(void *pvParameters)
{
    uint8_t data[128];
    int length = 0;

    while (1) {
        // Read data from UART
        length = uart_read_bytes(UART_NUM_0, data, sizeof(data)-1, 20 / portTICK_PERIOD_MS);
        if (length > 0) {
            // Check protocol start
            if (data[0] == PROTOCOL_START && data[length-1] == PROTOCOL_END) {
                uint8_t version = data[1];
                uint8_t cmd = data[2];
                uint8_t checksum = data[length-2];

                // Verify checksum
                uint8_t calculated_checksum = 0;
                for (int i = 1; i < length-2; i++) {
                    calculated_checksum ^= data[i];
                }

                if (calculated_checksum == checksum && version == PROTOCOL_VERSION) {
                    // Process command
                    switch(cmd) {
                        case CMD_START_CAPTURE:
                            if (current_state != STATE_CAPTURING) {
                                current_state = STATE_CAPTURING;
                                csi_data_count = 0;
                                ESP_LOGI(TAG, "Received start command. Starting CSI capture.");
                                // Send acknowledgment
                                uint8_t ack[] = {PROTOCOL_START, PROTOCOL_VERSION, CMD_ACK, 0x01, 0x00, 0x00, calculated_checksum, PROTOCOL_END};
                                uart_write_bytes(UART_NUM_0, (const char*)ack, sizeof(ack));
                            }
                            break;
                        case CMD_STOP_CAPTURE:
                            if (current_state == STATE_CAPTURING) {
                                current_state = STATE_STOPPED;
                                ESP_LOGI(TAG, "Received stop command. Stopping CSI capture. Total captured: %" PRIu32, csi_data_count);
                                // Send acknowledgment
                                uint8_t ack[] = {PROTOCOL_START, PROTOCOL_VERSION, CMD_ACK, 0x02, 0x00, 0x00, calculated_checksum, PROTOCOL_END};
                                uart_write_bytes(UART_NUM_0, (const char*)ack, sizeof(ack));
                            }
                            break;
                        case CMD_STATUS:
                            {
                                // Send status response
                                uint8_t status[] = {
                                    PROTOCOL_START, PROTOCOL_VERSION, CMD_STATUS,
                                    current_state, 
                                    (csi_data_count >> 24) & 0xFF, (csi_data_count >> 16) & 0xFF,
                                    (csi_data_count >> 8) & 0xFF, csi_data_count & 0xFF,
                                    0x00, PROTOCOL_END
                                };
                                // Calculate checksum
                                status[8] = 0;
                                for (int i = 1; i < 8; i++) {
                                    status[8] ^= status[i];
                                }
                                uart_write_bytes(UART_NUM_0, (const char*)status, sizeof(status));
                            }
                            break;
                        default:
                            ESP_LOGW(TAG, "Received unknown command: 0x%02X", cmd);
                            break;
                    }
                } else {
                    ESP_LOGW(TAG, "Invalid command packet or checksum mismatch");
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

    #if DEBUG_CSI
    ESP_LOGD(TAG, "CSI data: RSSI=%d, Channel=%d, Length=%d",
             rx_ctrl->rssi, rx_ctrl->channel, info->len);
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
    ESP_LOGI(TAG, "Waiting for上位机启动并发送开始命令...");

    // Keep main task alive
    while (1) {
        // Update status periodically
        if (current_state == STATE_WAITING_FOR_START) {
            ESP_LOGI(TAG, "Waiting for start command from上位机... Current count: %" PRIu32, csi_data_count);
        } else if (current_state == STATE_CAPTURING) {
            ESP_LOGI(TAG, "Capturing CSI data: %" PRIu32 " frames captured", csi_data_count);
        } else if (current_state == STATE_STOPPED) {
            ESP_LOGI(TAG, "Capture stopped. Total frames: %" PRIu32 ".", csi_data_count);
        }
        vTaskDelay(5000 / portTICK_PERIOD_MS);
    }
}