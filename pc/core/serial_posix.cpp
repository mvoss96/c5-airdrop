// Serial port on Linux; see serial.hpp.
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fstream>

#include "serial.hpp"

namespace c5::pc {

SerialPort::~SerialPort()
{
    close();
}

bool SerialPort::open(const std::string &name)
{
    close();
    busy_ = false;
    const int fd = ::open(name.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        busy_ = errno == EBUSY;
        return false;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {    // another program has it
        ::close(fd);
        busy_ = true;
        return false;
    }
    termios t = {};
    tcgetattr(fd, &t);
    cfmakeraw(&t);
    t.c_cflag |= CLOCAL | CREAD;
    tcsetattr(fd, TCSANOW, &t);
    // Linux sets DTR and RTS on open; clearing RTS while DTR stays set does not restart
    // the C5 (lessons.md, "USB link").
    int bits = TIOCM_DTR;
    ioctl(fd, TIOCMBIS, &bits);
    bits = TIOCM_RTS;
    ioctl(fd, TIOCMBIC, &bits);
    fd_ = fd;
    return true;
}

void SerialPort::close()
{
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

bool SerialPort::is_open() const
{
    return fd_ >= 0;
}

int SerialPort::read(uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    pollfd p = {fd_, POLLIN, 0};
    const int r = poll(&p, 1, static_cast<int>(timeout_ms));
    if (r < 0) {
        return -1;
    }
    if (r == 0) {
        return 0;
    }
    if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) {
        return -1;                              // unplugged
    }
    const ssize_t n = ::read(fd_, buf, cap);
    return n > 0 ? static_cast<int>(n) : -1;
}

bool SerialPort::write(const uint8_t *data, size_t len)
{
    while (len > 0) {
        pollfd p = {fd_, POLLOUT, 0};
        if (poll(&p, 1, 1000) <= 0 || (p.revents & (POLLERR | POLLHUP | POLLNVAL))) {
            return false;
        }
        const ssize_t n = ::write(fd_, data, len);
        if (n <= 0) {
            return false;
        }
        data += n;
        len -= static_cast<size_t>(n);
    }
    return true;
}

void SerialPort::set_dtr(bool on)
{
    int bits = TIOCM_DTR;
    ioctl(fd_, on ? TIOCMBIS : TIOCMBIC, &bits);
}

void SerialPort::set_rts(bool on)
{
    int bits = TIOCM_RTS;
    ioctl(fd_, on ? TIOCMBIS : TIOCMBIC, &bits);
}

std::vector<std::string> usb_serial_ports(uint16_t vid, uint16_t pid)
{
    namespace fs = std::filesystem;
    std::vector<std::string> out;
    char want_vid[8], want_pid[8];
    std::snprintf(want_vid, sizeof(want_vid), "%04x", vid);
    std::snprintf(want_pid, sizeof(want_pid), "%04x", pid);
    std::error_code ec;
    for (const auto &e : fs::directory_iterator("/sys/class/tty", ec)) {
        const std::string name = e.path().filename().string();
        if (name.rfind("ttyACM", 0) != 0) {
            continue;
        }
        // device/ is the USB interface; its parent holds the IDs of the USB device.
        const fs::path usb = fs::canonical(e.path() / "device", ec).parent_path();
        std::string v, p;
        std::ifstream(usb / "idVendor") >> v;
        std::ifstream(usb / "idProduct") >> p;
        if (v == want_vid && p == want_pid) {
            out.push_back("/dev/" + name);
        }
    }
    return out;
}

std::string usb_serial_number(const std::string &port)
{
    namespace fs = std::filesystem;
    // /dev/ttyACM0 -> /sys/class/tty/ttyACM0/device is the USB interface; its parent is the
    // USB device with the serial number.
    std::error_code ec;
    const fs::path tty = fs::path("/sys/class/tty") / fs::path(port).filename();
    const fs::path usb = fs::canonical(tty / "device", ec).parent_path();
    std::string serial;
    std::ifstream(usb / "serial") >> serial;
    return serial;
}

}  // namespace c5::pc
