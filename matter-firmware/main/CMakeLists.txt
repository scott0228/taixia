idf_component_register(
    SRCS
        "app_main.cpp"
        "http_ota.cpp"
        "matter_ac_bridge.cpp"
        "sync_policy.cpp"
        "taixia_codec.cpp"
        "taixia_uart.cpp"
    INCLUDE_DIRS
        "."
    REQUIRES
        driver
        esp_app_format
        esp_http_server
        esp_timer
        esp_wifi
        nvs_flash
        app_update
        esp_matter
)

target_compile_options(${COMPONENT_LIB} PRIVATE "-DCHIP_HAVE_CONFIG_H")
