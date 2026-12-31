idf_component_register(SRCS "main.c" "controller.c" "pad_ui.c" "pad_screen.c" "pad_radio.c"
  "passport_pad.c" "passport_pad_ble.c" "passport_pad_zh.c" "tideline/stroke.c"
  "passport_imu.c" "passport_imu_cal.c" "passport_battery.c"
  "passport_installer.c" "../shared/installer_handoff.c" "diagnostics.c"
  INCLUDE_DIRS "." "../shared"
  REQUIRES bootloader_support esp_app_format bsp bt spi_flash esp_partition esp_lcd nvs_flash esp_timer esp_system esp_hw_support esp_driver_usb_serial_jtag)
if(PASSPORT_REGION STREQUAL "intl")
  target_compile_definitions(${COMPONENT_LIB} PRIVATE PASSPORT_INTL=1)
endif()
