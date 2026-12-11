# The store program: started by the chip's main firmware for the launcher's STORE pages only, it has the WiFi and
# HTTPS that the main firmware leaves out. slotstore.c is the main firmware's own file (one slot format, written by
# both).
idf_component_register(SRCS "store_main.c" "link.c" "shop.c" "net.c" "bench.c" "fwsc.c" "catalog.c"
                            "../../usbkey-s3/main/slotstore.c"
                       INCLUDE_DIRS "." "../../usbkey-s3/main"
                       PRIV_REQUIRES esp_timer esp_psram esp_driver_uart esp_driver_gpio esp_partition nvs_flash
                                     esp_wifi esp_netif esp_event esp-tls mbedtls)
