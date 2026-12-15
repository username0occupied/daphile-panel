idf_component_register(SRCS "main.c" "usb_network.c" "lms.c" "input.c" "lcd.c" "panel_ui.c"
                            "audio_settings.c" "audio_panel.c" "panel_ble.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES esp_driver_gpio esp_driver_ledc esp_driver_rmt esp_driver_spi
                                     bt esp_event esp_http_client esp_hw_support esp_lcd esp_netif esp_timer lwip nvs_flash
                       EMBED_FILES "fonts/panel_font.bin")
