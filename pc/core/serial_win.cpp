// Serial port on Windows; see serial.hpp.
#include <windows.h>

#include <cfgmgr32.h>
#include <devguid.h>
#include <initguid.h>
#include <setupapi.h>

#include <cstdio>
#include <cstring>

#include "serial.hpp"

// GUID_DEVINTERFACE_COMPORT, defined here so no extra header is needed.
DEFINE_GUID(kComPortInterface, 0x86E0D1E0, 0x8089, 0x11D0, 0x9C, 0xE4, 0x08, 0x00, 0x3E, 0x30,
            0x1F, 0x73);

namespace c5::pc {

namespace {

// Wait for an overlapped operation; returns the bytes moved or -1.
int finish(HANDLE h, OVERLAPPED &ov, BOOL started)
{
    DWORD n = 0;
    if (!started && GetLastError() != ERROR_IO_PENDING) {
        return -1;
    }
    if (!GetOverlappedResult(h, &ov, &n, TRUE)) {
        return -1;
    }
    return static_cast<int>(n);
}

}  // namespace

SerialPort::~SerialPort()
{
    close();
}

bool SerialPort::open(const std::string &name)
{
    close();
    const std::string path = "\\\\.\\" + name;
    // Overlapped, so a read waiting in one thread does not hold up a write in another.
    HANDLE h = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        busy_ = GetLastError() == ERROR_ACCESS_DENIED;  // the port is opened exclusively
        return false;
    }
    busy_ = false;
    DCB dcb = {};
    dcb.DCBlength = sizeof(dcb);
    GetCommState(h, &dcb);
    dcb.BaudRate = 115200;                      // ignored by USB Serial/JTAG
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;
    dcb.fRtsControl = RTS_CONTROL_DISABLE;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    SetCommState(h, &dcb);
    handle_ = h;
    read_event_ = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    write_event_ = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    read_timeout_ = 0xffffffff;
    return true;
}

void SerialPort::close()
{
    for (void **h : {&handle_, &read_event_, &write_event_}) {
        if (*h) {
            CloseHandle(static_cast<HANDLE>(*h));
            *h = nullptr;
        }
    }
}

bool SerialPort::is_open() const
{
    return handle_ != nullptr;
}

int SerialPort::read(uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    HANDLE h = static_cast<HANDLE>(handle_);
    if (timeout_ms != read_timeout_) {
        // Return as soon as one byte is there, or after timeout_ms with nothing.
        COMMTIMEOUTS t = {};
        t.ReadIntervalTimeout = MAXDWORD;
        t.ReadTotalTimeoutMultiplier = MAXDWORD;
        t.ReadTotalTimeoutConstant = timeout_ms;
        t.WriteTotalTimeoutConstant = 1000;
        if (!SetCommTimeouts(h, &t)) {
            return -1;
        }
        read_timeout_ = timeout_ms;
    }
    OVERLAPPED ov = {};
    ov.hEvent = static_cast<HANDLE>(read_event_);
    const BOOL ok = ReadFile(h, buf, static_cast<DWORD>(cap), nullptr, &ov);
    return finish(h, ov, ok);
}

bool SerialPort::write(const uint8_t *data, size_t len)
{
    HANDLE h = static_cast<HANDLE>(handle_);
    OVERLAPPED ov = {};
    ov.hEvent = static_cast<HANDLE>(write_event_);
    const BOOL ok = WriteFile(h, data, static_cast<DWORD>(len), nullptr, &ov);
    return finish(h, ov, ok) == static_cast<int>(len);
}

void SerialPort::set_dtr(bool on)
{
    EscapeCommFunction(static_cast<HANDLE>(handle_), on ? SETDTR : CLRDTR);
}

void SerialPort::set_rts(bool on)
{
    EscapeCommFunction(static_cast<HANDLE>(handle_), on ? SETRTS : CLRRTS);
}

namespace {

// Call fn(port name, device instance) for each COM port whose instance ID starts with
// prefix (e.g. "USB\VID_303A&PID_1001"; empty: all).
template <typename Fn>
void for_each_port(const std::string &prefix, Fn fn)
{
    HDEVINFO set = SetupDiGetClassDevsA(&kComPortInterface, nullptr, nullptr,
                                        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) {
        return;
    }
    SP_DEVINFO_DATA dev = {};
    dev.cbSize = sizeof(dev);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &dev); i++) {
        char id[256];
        if (!SetupDiGetDeviceInstanceIdA(set, &dev, id, sizeof(id), nullptr) ||
            _strnicmp(id, prefix.c_str(), prefix.size()) != 0) {
            continue;
        }
        HKEY key = SetupDiOpenDevRegKey(set, &dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (key == INVALID_HANDLE_VALUE) {
            continue;
        }
        char name[32];
        DWORD size = sizeof(name);
        if (RegQueryValueExA(key, "PortName", nullptr, nullptr, reinterpret_cast<BYTE *>(name),
                             &size) == ERROR_SUCCESS) {
            fn(std::string(name), dev.DevInst);
        }
        RegCloseKey(key);
    }
    SetupDiDestroyDeviceInfoList(set);
}

}  // namespace

std::vector<std::string> usb_serial_ports(uint16_t vid, uint16_t pid)
{
    std::vector<std::string> out;
    char want[32];
    std::snprintf(want, sizeof(want), "USB\\VID_%04X&PID_%04X", vid, pid);
    for_each_port(want, [&](const std::string &name, DEVINST) { out.push_back(name); });
    return out;
}

std::string usb_serial_number(const std::string &port)
{
    std::string serial;
    for_each_port("", [&](const std::string &name, DEVINST inst) {
        // The port belongs to an interface (MI_00); its parent, the USB device, has an
        // instance ID ending in the serial number: USB\VID_303A&PID_1001\64:E8:33:B6:25:FC
        DEVINST parent = 0;
        char id[256];
        if (name == port && CM_Get_Parent(&parent, inst, 0) == CR_SUCCESS &&
            CM_Get_Device_IDA(parent, id, sizeof(id), 0) == CR_SUCCESS) {
            const char *last = std::strrchr(id, '\\');
            serial = last ? last + 1 : "";
        }
    });
    return serial;
}

}  // namespace c5::pc
