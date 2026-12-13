FILE(GLOB_RECURSE app_sources ${CMAKE_SOURCE_DIR}/src/*.c ${CMAKE_SOURCE_DIR}/src/*.cpp)

idf_component_register(
    SRCS ${app_sources}
    INCLUDE_DIRS "."
    REQUIRES
        app_update
        esp_adc
        esp_driver_gpio
        esp_driver_i2c
        esp_driver_spi
        esp_event
        esp_hw_support
        esp_netif
        esp_system
        esp_timer
        esp_wifi
        espressif__mdns
        freertos
        hal
        lwip
        mbedtls
        nvs_flash
        spi_flash
)

target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=panic_print_backtrace"
    "-Wl,--wrap=panic_abort"
    "-Wl,--wrap=bootloader_common_check_efuse_blk_validity"
)
