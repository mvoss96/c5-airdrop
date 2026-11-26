/*
 * USB frame link; see usb.hpp.
 */
#include "usb.hpp"

#include <atomic>
#include <cstdarg>
#include <cstdio>

#include <fcntl.h>

#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "link_codec.hpp"
#include "link_msg.hpp"
#include "link_session.hpp"

namespace c5::usb {

namespace {

// Room for about four of the largest frames: while the PC is slow to read, the connection
// task can go on reading sockets, so the TCP window towards the sender stays open.
constexpr uint32_t kTxBuffer = 16384;
static_assert(kTxBuffer >= 2 * link::kFrameMax, "send buffer must hold two frames");

constexpr size_t kLogLine = 200;

std::atomic<uint32_t> s_timeouts{0};
int s_fd = -1;
std::atomic<bool> s_log_active{false};
std::atomic<uint8_t> s_log_lowest{static_cast<uint8_t>(link::LogLevel::Warning)};

// The log path has its own buffers; it may be entered from any task.
SemaphoreHandle_t s_log_lock;
char s_line[kLogLine];
uint8_t s_log_payload[kLogLine + 1];
uint8_t s_log_frame[link::kFrameMax];

link::LogLevel level_of(char c)
{
    switch (c) {
    case 'E':
        return link::LogLevel::Error;
    case 'W':
        return link::LogLevel::Warning;
    case 'I':
        return link::LogLevel::Info;
    default:
        return link::LogLevel::Debug;
    }
}

// Never waits: a log call must not stall its task (lessons.md). Lines that find the
// lock taken or the send buffer full are dropped.
int log_vprintf(const char *fmt, va_list ap)
{
    if (!s_log_active.load(std::memory_order_relaxed) || !s_log_lock ||
        xSemaphoreTake(s_log_lock, 0) != pdTRUE) {
        return 0;
    }
    int n = vsnprintf(s_line, sizeof(s_line), fmt, ap);
    if (n > 0) {
        size_t len = static_cast<size_t>(n) < sizeof(s_line) ? static_cast<size_t>(n)
                                                             : sizeof(s_line) - 1;
        while (len && (s_line[len - 1] == '\n' || s_line[len - 1] == '\r')) {
            len--;
        }
        const link::LogLevel level = level_of(s_line[0]);
        if (len && static_cast<uint8_t>(level) <= s_log_lowest.load(std::memory_order_relaxed)) {
            link::Log m;
            m.level = level;
            m.text = s_line;
            m.len = len;
            const size_t f = link::encode_frame(m, s_log_payload, s_log_frame);
            usb_serial_jtag_write_bytes(s_log_frame, f, 0);
        }
    }
    xSemaphoreGive(s_log_lock);
    return n;
}

}  // namespace

void start()
{
    usb_serial_jtag_driver_config_t cfg = {};
    cfg.tx_buffer_size = kTxBuffer;
    cfg.rx_buffer_size = link::kUsbRxBuffer;
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&cfg));
    usb_serial_jtag_vfs_use_driver();
    s_fd = open("/dev/usbserjtag", O_RDWR | O_NONBLOCK);
    if (s_fd < 0) {
        ESP_LOGE("usb", "cannot open /dev/usbserjtag");
    }
    s_log_lock = xSemaphoreCreateMutex();
    esp_log_set_vprintf(log_vprintf);
}

size_t read(uint8_t *buf, size_t cap)
{
    const int n = usb_serial_jtag_read_bytes(buf, cap, 0);
    return n > 0 ? static_cast<size_t>(n) : 0;
}

int select_fd()
{
    return s_fd;
}

bool send(const uint8_t *frame, size_t len, uint32_t timeout_ms)
{
    const int n = usb_serial_jtag_write_bytes(frame, len, pdMS_TO_TICKS(timeout_ms));
    if (n != static_cast<int>(len)) {
        s_timeouts.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    return true;
}

void set_log(bool active, link::LogLevel lowest)
{
    s_log_lowest.store(static_cast<uint8_t>(lowest), std::memory_order_relaxed);
    s_log_active.store(active, std::memory_order_relaxed);
}

uint32_t timeouts()
{
    return s_timeouts.load(std::memory_order_relaxed);
}

}  // namespace c5::usb
