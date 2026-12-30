target_include_directories(${TARGET_NAME} PRIVATE "${CMAKE_CURRENT_LIST_DIR}")
target_compile_definitions(${TARGET_NAME} PRIVATE DMK_ANALOG_GAMEPAD=1)
target_sources(${TARGET_NAME} PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/analog_gamepad.c"
)
