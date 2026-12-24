idf_component_register(
    SRCS
        "wh_esp_main.c"
        "core/wh_client.c"
        "core/wh_crypto.c"
        "core/wh_disc.c"
        "core/wh_kbd.c"
        "core/wh_link.c"
        "core/wh_proto.c"
        "core/wh_switch.c"
        "bt/esp_hid_gap.c"
        "ctrl/wh_gatts.c"
    INCLUDE_DIRS
        "."
        "core"
        "bt"
        "ctrl"
)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
