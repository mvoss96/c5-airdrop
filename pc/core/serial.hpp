// Serial port for the stick's USB Serial/JTAG interface (Windows and Linux).
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace c5::pc {

class SerialPort {
public:
    SerialPort() = default;
    ~SerialPort();
    SerialPort(const SerialPort &) = delete;
    SerialPort &operator=(const SerialPort &) = delete;

    // Open e.g. "COM4" or "/dev/ttyACM0" with DTR set and RTS clear, so the C5 does not
    // restart (lessons.md, "USB link"). False if missing or in use by another program.
    bool open(const std::string &name);
    // After open() failed: whether another program has the port, rather than it being gone
    // (e.g. a chip that is restarting).
    bool busy() const { return busy_; }
    void close();
    bool is_open() const;

    // Bytes that arrived within timeout_ms; 0 if none, -1 if the port failed (unplugged).
    // Reading and writing may happen from two threads at once.
    int read(uint8_t *buf, size_t cap, uint32_t timeout_ms);
    // Write all of data; false if the device did not take it within 1 s or the port failed.
    bool write(const uint8_t *data, size_t len);
    // Set or clear one control line; the C5 resets into its ROM loader on a sequence of
    // these (flasher.cpp).
    void set_dtr(bool on);
    void set_rts(bool on);

private:
    bool busy_ = false;
#ifdef _WIN32
    // HANDLEs, kept opaque to keep windows.h out of this header.
    void *handle_ = nullptr;
    void *read_event_ = nullptr;
    void *write_event_ = nullptr;
    uint32_t read_timeout_ = 0xffffffff;        // read timeout currently set on the port
#else
    int fd_ = -1;
#endif
};

// Serial ports of USB devices with this vendor and product ID, e.g. {"COM4"}.
std::vector<std::string> usb_serial_ports(uint16_t vid, uint16_t pid);
// The USB serial number of the device behind a port; Espressif chips report their MAC.
// Empty if not found.
std::string usb_serial_number(const std::string &port);

}  // namespace c5::pc
