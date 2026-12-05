set(srcs "main.c"
         "n2k/n2k_bridge.cpp"
         "n2k/n2k_channels.c")

# Optional parts are built only on hardware that has them; see "NMEA 2000
# Device" in menuconfig (main/Kconfig.projbuild) and the board profiles in
# boards/.
if(CONFIG_APP_DISPLAY)
    list(APPEND srcs "ui/ui_main.c"
                     "ui/ui_menu.c"
                     "ui/ui_gauge_frame.c"
                     "ui/ui_dial_gauge.c"
                     "ui/ui_engine_gauges.c"
                     "ui/ui_prefs.c"
                     "ui/ui_rudder_gauge.c"
                     "ui/ui_heading_gauge.c")
endif()

# The autopilot page: protocol in autopilot/, screens in ui/ui_ap_*.
if(CONFIG_APP_AUTOPILOT)
    list(APPEND srcs "ui/ui_autopilot.c"
                     "ui/ui_ap_button.c"
                     "ui/ui_ap_settings.c")
    if(CONFIG_AUTOPILOT_CALIBRATION)
        list(APPEND srcs "ui/ui_ap_calibration.c")
    endif()
    if(CONFIG_AUTOPILOT_YDAP04)
        list(APPEND srcs "autopilot/ap_ydap04.cpp"
                         "autopilot/ap_ydap04_tables.c")
    endif()
endif()

if(CONFIG_N2K_RUDDER_LOCAL)
    list(APPEND srcs "sensors/rudder_sensor.c")
endif()

if(CONFIG_SCREEN_CAPTURE)
    list(APPEND srcs "diag/screen_capture.c"
                     "ui/ui_dev.c")
endif()

# REQUIRES stays unconditional: IDF expands component requirements before
# sdkconfig is loaded, so a CONFIG_ test cannot choose them. On a headless
# build the display component is therefore still compiled, but nothing calls
# it and the linker leaves it out of the image.
idf_component_register(SRCS ${srcs}
                    INCLUDE_DIRS "." "ui" "sensors" "n2k" "autopilot"
                    REQUIRES esp_driver_mcpwm esp_driver_gpio esp_timer esp_hw_support
                             # vfs: IDF's usb_serial_jtag_vfs.h includes esp_vfs.h
                             # without its component requiring vfs.
                             esp_driver_usb_serial_jtag vfs
                             nvs_flash
                             NMEA2000 NMEA2000_twai
                             waveshare_esp32_s3_touch_lcd_4_3)
