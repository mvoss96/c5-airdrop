idf_component_register(SRCS "main.cpp" "connections.cpp" "echo.cpp" "messages.cpp"
                       PRIV_REQUIRES core platform esp_timer esp_app_format heap lwip
                                     spi_flash esp_driver_gpio)
target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu++17)
