idf_component_register(
    SRCS "main.cpp"
    INCLUDE_DIRS "."
    REQUIRES lysedge_common lysedge_models esp_timer esp_driver_usb_serial_jtag esp_psram esp_hw_support esp_system
)
