# == DO NOT EDIT THE FOLLOWING LINES for the Raspberry Pi Pico VS Code Extension to work ==
if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.3.1)
set(toolchainVersion 15_2_Rel1)
set(picotoolVersion 2.3.1)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if (EXISTS ${picoVscode})
    include(${picoVscode})
endif()
# ====================================================================================
set(PICO_BOARD pico CACHE STRING "Board type")

cmake_minimum_required(VERSION 3.27)

include(pico_sdk_import.cmake)

project(zxpicojoym)

pico_sdk_init()

add_executable(zxpicojoym
    zxpicojoym.c
)

pico_generate_pio_header(zxpicojoym ${CMAKE_CURRENT_LIST_DIR}/zxpicojoym.pio)
pico_generate_pio_header(zxpicojoym ${CMAKE_CURRENT_LIST_DIR}/zxpicojoym_k.pio)

target_link_libraries(zxpicojoym pico_stdlib hardware_i2c hardware_pio hardware_dma hardware_flash)

pico_add_extra_outputs(zxpicojoym)

pico_enable_stdio_usb(zxpicojoym 1) 