# Third-party code and data

The project is MIT licensed (see [LICENSE](LICENSE)) except for the parts listed here.

## ESP-IDF USB Serial/JTAG driver

`firmware/components/esp_driver_usb_serial_jtag` is a copy of the driver of the same name
from [ESP-IDF](https://github.com/espressif/esp-idf) v6.1. Copyright 2015-2026 Espressif
Systems (Shanghai) CO LTD. It is licensed under the Apache License 2.0; the licence text is in
[firmware/components/esp_driver_usb_serial_jtag/LICENSE](firmware/components/esp_driver_usb_serial_jtag/LICENSE).

`src/usb_serial_jtag.c` was changed: the receive interrupt reads the packet length once, and
the interrupt runs at level 3. The changes are marked "c5-airdrop" in the file.

## ESP32Drop

[ESP32Drop](https://github.com/s-iwaki-d/ESP32Drop) documented the AWDL frame layout, the
mDNS records and the BLE wake-up advertisement that parts of `firmware/core` and
`firmware/platform` follow. `firmware/tests/reference/inputs/gauge_ps.txt` holds lines taken
from its `testdata/trace3.txt`.

```
Copyright (c) 2026 MIRO

Permission to use, copy, modify, and/or distribute this software for any purpose
with or without fee is hereby granted.

THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH
REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND
FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT,
INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS
OF USE, DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER
TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF
THIS SOFTWARE.
```
