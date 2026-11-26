/*
 * BLE wake; see ble.hpp. Advertisement payload and HCI sequence follow the prototype
 * (firmware/main/ble_wake.c), which follows ESP32Drop (ISC licence). The eight
 * identifier bytes in the payload are synthetic and identify nobody.
 */
#include "ble.hpp"

#include <cstdint>
#include <cstring>

#include "esp_bt.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace c5::ble {

namespace {

const char *TAG = "ble";

constexpr uint32_t kAdvertiseMs = 1000;

// Apple Continuity advertisement, type 0x05 = AirDrop.
constexpr uint8_t kWakeAdv[24] = {
    0x17,                       // AD element length
    0xFF, 0x4C, 0x00,           // manufacturer specific data, Apple
    0x05, 0x12,                 // Continuity type AirDrop, 18 bytes follow
    0x40,                       // flags
    0xE5, 0x32, 0x0D,
    0x00, 0x00, 0x00, 0x00,
    0x03,                       // version
    0xA1, 0x7C, 0x3B, 0x90,     // synthetic identifier
    0x5E, 0x04, 0xD2, 0x68,
    0x00,
};

// HCI opcodes
constexpr uint16_t kReset = 0x0c03;
constexpr uint16_t kSetRandomAddress = 0x2005;
constexpr uint16_t kSetAdvParams = 0x2006;
constexpr uint16_t kSetAdvData = 0x2008;
constexpr uint16_t kSetAdvEnable = 0x200a;

SemaphoreHandle_t s_cmd_done;
TaskHandle_t s_task;
volatile uint16_t s_ack_opcode;
volatile uint8_t s_ack_status;
uint8_t s_addr[6];                              // random static address, new per start

// HCI event from the controller; only Command Complete events matter here.
int hci_event(uint8_t *d, uint16_t n)
{
    if (n >= 7 && d[0] == 0x04 && d[1] == 0x0e) {
        s_ack_opcode = static_cast<uint16_t>(d[4] | (d[5] << 8));
        s_ack_status = d[6];
        BaseType_t woken = pdFALSE;
        xSemaphoreGiveFromISR(s_cmd_done, &woken);
        if (woken) {
            portYIELD_FROM_ISR();
        }
    }
    return 0;
}

void hci_ready() {}

const esp_vhci_host_callback_t kVhci = {hci_ready, hci_event};

// Send one HCI command and wait for its Command Complete; returns the HCI status, or -1.
int hci_cmd(uint16_t opcode, const uint8_t *params, uint8_t len)
{
    uint8_t buf[4 + 32];
    buf[0] = 0x01;                              // H4 command packet
    buf[1] = static_cast<uint8_t>(opcode);
    buf[2] = static_cast<uint8_t>(opcode >> 8);
    buf[3] = len;
    if (len) {
        std::memcpy(&buf[4], params, len);
    }
    for (int i = 0; i < 100 && !esp_vhci_host_check_send_available(); i++) {
        vTaskDelay(1);
    }
    s_ack_opcode = 0;
    esp_vhci_host_send_packet(buf, static_cast<uint16_t>(4 + len));
    for (int i = 0; i < 10; i++) {
        if (xSemaphoreTake(s_cmd_done, pdMS_TO_TICKS(200)) != pdTRUE) {
            break;
        }
        if (s_ack_opcode == opcode) {
            return s_ack_status;
        }
    }
    return -1;
}

// Start the controller and configure the advertisement (not yet sending).
bool controller_start()
{
    // ESP-IDF's macro leaves two newer fields out; they become 0, as in C.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
    esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
#pragma GCC diagnostic pop
    esp_err_t err = esp_bt_controller_init(&cfg);
    if (err == ESP_OK) {
        err = esp_bt_controller_enable(ESP_BT_MODE_BLE);
    }
    if (err == ESP_OK) {
        err = esp_vhci_host_register_callback(&kVhci);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "controller start failed: %s", esp_err_to_name(err));
        return false;
    }
    // 30 ms interval (48 x 0.625 ms), non-connectable, random address, all three channels
    constexpr uint8_t params[15] = {0x30, 0x00, 0x30, 0x00, 0x03, 0x01, 0, 0,
                                    0,    0,    0,    0,    0,    0x07, 0};
    uint8_t data[32] = {sizeof(kWakeAdv)};
    std::memcpy(&data[1], kWakeAdv, sizeof(kWakeAdv));
    int rc = hci_cmd(kReset, nullptr, 0);
    if (rc == 0) {
        rc = hci_cmd(kSetRandomAddress, s_addr, sizeof(s_addr));
    }
    if (rc == 0) {
        rc = hci_cmd(kSetAdvParams, params, sizeof(params));
    }
    if (rc == 0) {
        rc = hci_cmd(kSetAdvData, data, sizeof(data));
    }
    if (rc != 0) {
        ESP_LOGW(TAG, "HCI setup failed: %d", rc);
        return false;
    }
    return true;
}

void controller_stop()
{
    esp_bt_controller_disable();
    esp_bt_controller_deinit();
}

void set_advertising(bool on)
{
    const uint8_t enable = on ? 1 : 0;
    if (hci_cmd(kSetAdvEnable, &enable, 1) != 0) {
        ESP_LOGW(TAG, "advertising %s failed", on ? "on" : "off");
    }
}

// Priority 3: below the connection task; the wake is not time-critical to the ms.
void task(void *)
{
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        const int64_t t0 = esp_timer_get_time();
        if (controller_start()) {
            set_advertising(true);
            ESP_LOGI(TAG, "advertising %lld ms after the request, heap free %u",
                     (esp_timer_get_time() - t0) / 1000,
                     static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
            vTaskDelay(pdMS_TO_TICKS(kAdvertiseMs));
            set_advertising(false);
        }
        controller_stop();
        ulTaskNotifyTake(pdTRUE, 0);            // requests during the second are done
    }
}

}  // namespace

void start()
{
    // random static address: the two top bits of the most significant byte set; HCI
    // sends it least significant byte first
    esp_fill_random(s_addr, sizeof(s_addr));
    s_addr[5] |= 0xc0;
    s_cmd_done = xSemaphoreCreateBinary();
    xTaskCreate(task, "ble", 3072, nullptr, 3, &s_task);
}

void wake()
{
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
}

}  // namespace c5::ble
