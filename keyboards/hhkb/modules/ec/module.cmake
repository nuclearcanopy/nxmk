target_sources(${TARGET_NAME} PRIVATE
    "${DMK_ROOT}/dmk_core/features/ec_curve.c"
    "${CMAKE_CURRENT_LIST_DIR}/classic_matrix.c"
    "${CMAKE_CURRENT_LIST_DIR}/ec_settings.c"
    "${CMAKE_CURRENT_LIST_DIR}/matrix.c"
    "${CMAKE_CURRENT_LIST_DIR}/rapid_trigger.c"
    "${CMAKE_CURRENT_LIST_DIR}/sof_lock.c"
)
# LTO is global (top-level CMakeLists); scan/ISR sources opt out so their
# instruction streams stay byte-identical to the tuned non-LTO codegen.
set_property(SOURCE
    "${CMAKE_CURRENT_LIST_DIR}/classic_matrix.c"
    "${CMAKE_CURRENT_LIST_DIR}/matrix.c"
    "${CMAKE_CURRENT_LIST_DIR}/rapid_trigger.c"
    "${CMAKE_CURRENT_LIST_DIR}/sof_lock.c"
    "${DMK_ROOT}/lib/tinyusb/src/portable/st/stm32_fsdev/dcd_stm32_fsdev.c"
    "${DMK_ROOT}/platforms/stm32l072/freertos_port/port.c"
    APPEND PROPERTY COMPILE_OPTIONS -fno-lto)
# Keep VIA dispatch and resumable storage within the Hybrid flash budget.
# Acquisition retains its explicit O2 setting and is compiled separately.
set_property(SOURCE "${DMK_ROOT}/dmk_core/features/vial.c"
    "${CMAKE_CURRENT_LIST_DIR}/../via_settings/hhkb_keymap_storage.c"
    APPEND PROPERTY COMPILE_OPTIONS -Oz)
target_link_options(${TARGET_NAME} PRIVATE -flto -fno-ipa-icf)

target_compile_definitions(${TARGET_NAME} PRIVATE HHKB_USB_REPORT_DIAGNOSTICS=1)
