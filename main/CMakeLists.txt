idf_component_register(
    SRCS
        "main.c"
        "app_namecard.c"
        "app_net.c"
        "app_todo.c"
        "app_recorder.c"
        "app_reader.c"
        "app_transfer.c"
        "app_xiaozhi.c"
    INCLUDE_DIRS
        "."
    EMBED_FILES
        "assets/gbk_table.bin"
    REQUIRES
        bsp_board
        nvs_flash
        esp_timer
        esp_wifi
        esp_netif
        esp_event
        esp_http_server
        esp_http_client
        esp-tls
        mbedtls
        tcp_transport
        json
        esp-opus
        lwip
)

# 上游代码在 GCC 14.2 下会触发以下告警，旧工具链不报错。
# 这里只把这几类告警的 -Werror 关掉，不改任何代码行为。
target_compile_options(${COMPONENT_LIB} PRIVATE
    -Wno-error=format
    -Wno-error=format-truncation
    -Wno-error=stringop-truncation
)
