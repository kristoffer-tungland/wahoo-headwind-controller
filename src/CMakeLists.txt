FILE(GLOB_RECURSE app_sources ${CMAKE_SOURCE_DIR}/src/*.c)

idf_component_register(
    SRCS ${app_sources}
    REQUIRES
        bt
        mqtt
        esp_wifi
        nvs_flash
        esp_event
        esp_netif
        esp_http_server
        driver
)
