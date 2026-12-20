idf_component_register(
    SRCS
        "app_main.c"
        "input/tab5_keyboard_input.cpp"
        "ui/shell.c"
        "ui/tab5_ui_icons.c"
        "device_control/tab5_device_control.c"
        "xiaozhi/tab5_xiaozhi_service.c"
        "audio/tab5_audio_probe.c"
        "audio/tab5_xiaozhi_audio.c"
        "media/media_service.c"
        "media/picture_preview.c"
        "network/tab5_network_probe.c"
        "network/tab5_media_upload.c"
        "storage/sdcard_probe.c"
        "storage/usb_storage.c"
        "fonts/tab5_ui_zh_28.c"
        "fonts/tab5_ui_zh_22.c"
        "robot/tab5_tonybot_service.c"
        "power/tab5_battery_monitor.c"
        "network/sdio_rx_compat.c"
    INCLUDE_DIRS "." "ui" "input" "device_control" "xiaozhi" "audio" "media" "network" "storage" "fonts" "robot" "power"
    REQUIRES m5stack_tab5 m5_tab5_keyboard_component lvgl esp_hosted esp_xiaozhi esp_audio_codec mcp-c-sdk esp_wifi esp_event esp_netif lwip nvs_flash usb_host_msc freertos heap esp_hw_support esp_driver_i2c cjson esp_http_server
    EMBED_TXTFILES "network/tab5_media_upload.html"
)

# ESP-Hosted 3.1.0 + C6 firmware older than 2.12.0: keep the SDIO RX staging
# buffers growing on demand instead of locking them to a one-frame target.
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=eh_host_bus_sdio_set_rx_staging_target"
    "-Wl,--undefined=__wrap_eh_host_bus_sdio_set_rx_staging_target"
)
