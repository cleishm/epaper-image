# The test sources are the host suite's own files, compiled in place.
set(T "${CMAKE_CURRENT_LIST_DIR}/../..")
# esp32s3 can add PSRAM to the heap (sdkconfig.qemu.esp32s3 turns it on under
# QEMU). Its option exists only when esp_psram is in the build.
set(psram)
if(IDF_TARGET STREQUAL "esp32s3")
    set(psram esp_psram)
endif()
idf_component_register(
    SRCS "app_main.c"
         "${T}/test_list.c"
         "${T}/test_strerror.c"
         "${T}/test_version.c"
         "${T}/test_panel_id.c"
         "${T}/test_math.c"
         "${T}/test_dither.c"
         "${T}/test_intent.c"
         "${T}/test_converter.c"
         "${T}/test_grey.c"
         "${T}/test_colour_panel.c"
         "${T}/test_resampler.c"
         "${T}/test_preview.c"
         "${T}/test_schedule.c"
    PRIV_INCLUDE_DIRS "${T}" "${T}/../src"
    PRIV_REQUIRES epaper-image unity esp_timer ${psram}
)
# Same FP flags as the host test build. The 2^31-iteration exhaustive cbrt
# test is skipped (it would take hours emulated).
target_compile_options(${COMPONENT_LIB} PRIVATE -ffp-contract=off)
target_compile_definitions(${COMPONENT_LIB} PRIVATE EPI_TEST_EXHAUSTIVE=0)
# The classic ESP32 has no PSRAM here: its heap cannot hold a colour
# converter's default workspace beside the golden tests' images.
if(IDF_TARGET STREQUAL "esp32")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE EPI_TEST_LOW_MEMORY=1)
endif()
# Without PSRAM the heap is too small for a colour panel built from inks (about
# 300 KB), so its tests are ignored. This is the case on esp32 and esp32c3,
# and on esp32s3 hardware.
if(NOT CONFIG_SPIRAM)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE EPI_TEST_INK_COLOUR_PANELS=0)
endif()
