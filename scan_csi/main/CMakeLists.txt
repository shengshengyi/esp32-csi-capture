idf_component_register(SRCS "app_main.c"
                    INCLUDE_DIRS ""
                    PRIV_REQUIRES driver
                    REQUIRES esp_wifi nvs_flash esp_netif esp_timer)