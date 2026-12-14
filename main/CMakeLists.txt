idf_component_register(
    SRCS
        "app_main.c"
        "input/tab5_keyboard_input.cpp"
        "ui/shell.c"
        "device_control/tab5_device_control.c"
        "xiaozhi/tab5_xiaozhi_service.c"
        "audio/tab5_audio_probe.c"
        "audio/tab5_xiaozhi_audio.c"
        "media/media_service.c"
        "media/picture_preview.c"
        "network/tab5_network_probe.c"
        "storage/sdcard_probe.c"
        "storage/usb_storage.c"
        "fonts/tab5_ui_zh_28.c"
        "fonts/tab5_ui_zh_22.c"
    INCLUDE_DIRS "." "ui" "input" "device_control" "xiaozhi" "audio" "media" "network" "storage" "fonts"
    REQUIRES m5stack_tab5 m5_tab5_keyboard_component lvgl esp_hosted esp_xiaozhi esp_audio_codec mcp-c-sdk esp_wifi esp_event esp_netif lwip nvs_flash usb_host_msc freertos heap esp_hw_support
)
