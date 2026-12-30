include("${DMK_ROOT}/modules/analog/calibration/module.cmake")
include("${DMK_ROOT}/modules/analog/deep_repeat/module.cmake")
include("${DMK_ROOT}/modules/analog/rapid_trigger/module.cmake")
if(HHKB_BUILD_MIDI)
    include("${DMK_ROOT}/modules/analog/analog_midi/module.cmake")
    dmk_analog_midi_enable_runtime(${TARGET_NAME})
endif()
if(HHKB_BUILD_GAMEPAD)
    include("${DMK_ROOT}/modules/analog/analog_gamepad/module.cmake")
endif()
target_sources(${TARGET_NAME} PRIVATE
    "${DMK_ROOT}/dmk_core/features/analog_snapshot.c"
    "${CMAKE_CURRENT_LIST_DIR}/classic_matrix.c"
    "${CMAKE_CURRENT_LIST_DIR}/ec_settings.c"
    "${CMAKE_CURRENT_LIST_DIR}/matrix.c"
    "${CMAKE_CURRENT_LIST_DIR}/sof_lock.c"
)
# LTO is global (top-level CMakeLists); scan/ISR sources opt out so their
# instruction streams stay byte-identical to the tuned non-LTO codegen.
set_property(SOURCE
    "${CMAKE_CURRENT_LIST_DIR}/classic_matrix.c"
    "${CMAKE_CURRENT_LIST_DIR}/matrix.c"
    "${DMK_ROOT}/modules/analog/rapid_trigger/rapid_trigger.c"
    "${CMAKE_CURRENT_LIST_DIR}/sof_lock.c"
    "${DMK_ROOT}/lib/tinyusb/src/portable/st/stm32_fsdev/dcd_stm32_fsdev.c"
    "${DMK_ROOT}/keyboards/modules/stm32_common/freertos_port/port.c"
    APPEND PROPERTY COMPILE_OPTIONS -fno-lto)
# Keep VIA dispatch and resumable storage within the Hybrid flash budget.
# Acquisition retains its explicit O2 setting and is compiled separately.
set_property(SOURCE "${DMK_ROOT}/dmk_core/features/vial.c"
    "${DMK_ROOT}/modules/analog/deep_repeat/deep_repeat.c"
    "${CMAKE_CURRENT_LIST_DIR}/../via_settings/hhkb_keymap_storage.c"
    APPEND PROPERTY COMPILE_OPTIONS -Oz)
target_link_options(${TARGET_NAME} PRIVATE -flto -fno-ipa-icf)

target_compile_definitions(${TARGET_NAME} PRIVATE HHKB_USB_REPORT_DIAGNOSTICS=1 HHKB_DEEP_REPEAT=1)
