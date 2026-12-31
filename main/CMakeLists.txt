idf_component_register(SRCS "main.c" "controller.c" "mouse.c"
        PRIV_REQUIRES bt console esp_timer nvs_flash)

foreach(symbol IN ITEMS r_llc_llcp_send_eco r_lld_con_param_update)
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}" "-Wl,-u,__wrap_${symbol}")
endforeach()

# esp_libc wraps __bufio_setvbuf, but the linker can pass its archive before anything asks for the wrapper.
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,-u,__wrap___bufio_setvbuf")
