idf_component_register(
    SRCS
        "src/core_list_join.c"
        "src/core_main.c"
        "src/core_matrix.c"
        "src/core_state.c"
        "src/core_util.c"
        "core_portme.c"
    INCLUDE_DIRS "include" "src"
    REQUIRES esp_timer esp_hw_support
)

set_source_files_properties("src/core_main.c" PROPERTIES COMPILE_DEFINITIONS "main=coremark_eembc_main")
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -Wno-unused-variable -Wno-unused-but-set-variable)
