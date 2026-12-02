idf_component_register(SRCS "main.c" INCLUDE_DIRS "." PRIV_REQUIRES esp_driver_uart esp_driver_usb_serial_jtag esp_driver_gpio efuse esp_hw_support esp_partition nvs_flash json)
