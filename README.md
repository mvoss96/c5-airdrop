# C5 AirDrop

AirDrop for Windows. Send photos and files from an iPhone, iPad or Mac to your PC and back,
the same way you would between two Apple devices.

AirDrop runs over AWDL, Apple's own peer-to-peer Wi-Fi, which a PC's Wi-Fi cannot speak. A
small USB stick with an ESP32-C5 takes over the radio part; the program on the PC handles
the rest. To Apple devices the PC is an ordinary AirDrop target.

![The send window, the settings and the notification that asks to accept a file](docs/images/overview.png)

## What it does

- **Receive** photos, videos and files from iPhone, iPad and Mac. A Windows notification
  asks first, then the files go to Downloads.
- **Send** files to Apple devices: drag them into the window, or right-click in Explorer
  and pick *Send to > C5 AirDrop*.
- **Flash the stick itself.** The program finds any ESP32-C5 on USB and installs or
  updates the firmware. You don't need esptool or a driver.

Speed is about 0.6 to 0.9 MB/s in both directions. The USB link to the C5 caps it near
0.9 MB/s. That's fine for photos and short videos, but slow for a 2 GB file.

## What you need

- An ESP32-C5 board, connected through the chip's own USB port. On a board with two USB
  ports, use the one marked *USB*, not *UART*. Tested with the ESP32-C5 SuperMini.
- Or the project's own stick: [c5-stick-h4](hardware) is an ESP32-C5 board whose edge is
  the USB-A plug, with a printed two-part case. Gerber files, parts list and the case's
  print files are in [hardware](hardware).
- Windows 11, 64-bit. Administrator rights are not needed.
- An iPhone, iPad or Mac with AirDrop.

## Install

1. Download `C5AirDrop-<version>-win-Setup.exe` from
   [Releases](https://github.com/mvoss96/c5-airdrop/releases) and run it. The installer is
   not signed yet. When SmartScreen warns you, click *More info > Run anyway*.
2. Plug in the board. Click the C5 AirDrop icon in the notification area, then the gear
   icon. The board shows up under *Stick*: click *Install* to install the firmware.
3. The PC now shows up in AirDrop on nearby Apple devices.

The program is in English, or in German when Windows is set to German.

When you send to an iPhone, set its AirDrop to *Everyone for 10 Minutes*. Your PC is not
in its contacts.

## Limits

- Windows only. The core also builds on Linux, but there is no Linux front end yet.
- One transfer at a time. Other senders wait.
- Range is a few metres. Apple devices ignore AWDL peers with a weak signal.
- A Mac sends over AWDL only while its AirDrop window is open. An iPhone with its screen
  off barely listens.

## LED

Boards with a user LED can light it when data goes in or out. Set the GPIO and the mode
under *Settings > LED on the stick* (GPIO23 on c5-stick-h4). The pin is stored on the stick.

## How it works

The stick runs AWDL, the BLE advertisement that wakes Apple devices, mDNS, IPv6 and TCP.
It talks to the PC over USB with a small framed protocol. The PC program does TLS, HTTP,
binary plists, the cpio/gzip archives AirDrop uses, and the Windows interface. Both sides
share the protocol code in `firmware/core`.

- [docs/plan.md](docs/plan.md): design decisions and the USB protocol
- [docs/lessons.md](docs/lessons.md): measurements, Apple quirks and what didn't work

## Building

Firmware (ESP-IDF v6.1):

```
cd firmware
idf.py build
```

PC program (Visual Studio 2022 Build Tools, CMake, Ninja, vcpkg), from a developer shell:

```
cmake -S pc -B pc/build -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
cmake --build pc/build
ctest --test-dir pc/build
```

Releases are built by GitHub Actions (`.github/workflows`). After a change to the
interface, `python tools/readme-image/update.py` renews the picture at the top.

## Credits

- [OpenDrop](https://github.com/seemoo-lab/opendrop) and [OWL](https://github.com/seemoo-lab/owl)
  from the Secure Mobile Networking Lab, TU Darmstadt. Their work documented AirDrop and AWDL.
- ESP32Drop (ISC licence): AWDL frame layout and mDNS records.

## License

MIT, see [LICENSE](LICENSE). Third-party code and data and their licences are listed in
[THIRD_PARTY.md](THIRD_PARTY.md).

This project is not affiliated with Apple. AirDrop, iPhone, iPad and Mac are trademarks
of Apple Inc.
