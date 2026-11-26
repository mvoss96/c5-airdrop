# ESP-IDF glue: radio, network interface, settings store, USB link, BLE wake.
idf_component_register(SRCS "radio.cpp" "netif.cpp" "store.cpp" "usb.cpp" "ble.cpp"
                       INCLUDE_DIRS "."
                       REQUIRES core
                       PRIV_REQUIRES esp_wifi esp_netif esp_event esp_timer esp_ringbuf nvs_flash
                                     lwip bootloader_support esp_driver_usb_serial_jtag bt heap)
target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu++17)
