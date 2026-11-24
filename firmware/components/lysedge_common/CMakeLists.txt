idf_component_register(
    SRCS "lysedge_proto.c" "lysedge_stats.c" "lysedge_hw.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_tsens esp_timer spi_flash esp_psram app_update esp_mm esp_system esp_hw_support
)
