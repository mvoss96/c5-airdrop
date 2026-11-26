/*
 * Settings in NVS; see store.hpp.
 */
#include "store.hpp"

#include <cstring>

#include "esp_log.h"
#include "link_types.hpp"
#include "nvs.h"
#include "nvs_flash.h"

namespace c5::store {

namespace {

const char *TAG = "store";
constexpr char kNamespace[] = "c5airdrop";
constexpr char kCountry[] = "country";
constexpr char kLedPin[] = "led_pin";
constexpr uint8_t kNoLedPin = link::kNoLedPin;

}  // namespace

bool init()
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_flash_init: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

bool country(char out[3])
{
    nvs_handle_t h;
    if (nvs_open(kNamespace, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t len = 3;
    const bool ok = nvs_get_str(h, kCountry, out, &len) == ESP_OK && len == 3;
    nvs_close(h);
    return ok;
}

bool set_country(const char *cc)
{
    char value[3] = {cc[0], cc[1], '\0'};
    nvs_handle_t h;
    if (nvs_open(kNamespace, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    const bool ok = nvs_set_str(h, kCountry, value) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

uint8_t led_pin()
{
    nvs_handle_t h;
    if (nvs_open(kNamespace, NVS_READONLY, &h) != ESP_OK) {
        return kNoLedPin;
    }
    uint8_t pin = kNoLedPin;
    if (nvs_get_u8(h, kLedPin, &pin) != ESP_OK) {
        pin = kNoLedPin;
    }
    nvs_close(h);
    return pin;
}

bool set_led_pin(uint8_t pin)
{
    nvs_handle_t h;
    if (nvs_open(kNamespace, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    const bool ok = nvs_set_u8(h, kLedPin, pin) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

}  // namespace c5::store
