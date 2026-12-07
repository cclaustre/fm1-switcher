idf_component_register(SRCS "main.c" "slotstore.c"
                       PRIV_REQUIRES esp_driver_gpio esp_driver_ledc esp_timer esp_psram esp_driver_uart esp_partition nvs_flash app_update esp_app_format
                       EMBED_FILES "../splash/splash.bin" "../flashhelper/flashhelper.bin")
