# avi_source_sd.c 内部用 #if CONFIG_EPASS_MJPEG_SOURCE_SD 保护（关闭时编译为空），
# 因此始终编译并始终链接 sdmmc/fatfs，避免 CMake 两遍处理时条件依赖失效。
idf_component_register(
    SRCS "app_main.c" "display/st7789.c" "led/ambient_led.c"
         "video/mjpeg_player.c" "video/avi_source_flash.c" "video/avi_source_sd.c"
         "ui/app.c" "ui/player.c" "ui/menu.c" "ui/font_loader.c" "ui/boot_anim.c"
         "ui/sd_card.c" "ui/anim_source.c" "ui/battery_source.c" "ui/battery_widget.c"
         "ui/friend_overlay.c" "ui/settings_store.c"
         "wifi/wifi_discovery.c" "wifi/bump_transfer.c" "wifi/phone_sync.c"
         "input/adc_keys.c"
    INCLUDE_DIRS "." "display" "video" "ui" "input" "wifi" "led"
    PRIV_REQUIRES esp_lcd lvgl esp_lvgl_port driver esp_new_jpeg esp_timer sdmmc fatfs esp_adc esp_driver_ledc esp_wifi esp_netif nvs_flash cjson lwip esp_event esp_hw_support spi_flash esp_psram esp_app_format esp_http_server led_strip
    EMBED_FILES "assets/sintro.avi" "assets/APHT.ttf"
)
