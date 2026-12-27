cmake_minimum_required(VERSION 3.13)

include(pico_sdk_import.cmake)

project(pico2w_app C CXX ASM)

# 初始化 RP2350 / Pico 2 W SDK 環境
pico_sdk_init()

# 1. FreeRTOS-Kernel 路徑（預設沿用 Linux VM 路徑，也可用 -DFREERTOS_KERNEL_PATH=... 覆寫）
if(NOT DEFINED FREERTOS_KERNEL_PATH)
    if(DEFINED ENV{FREERTOS_KERNEL_PATH})
        set(FREERTOS_KERNEL_PATH "$ENV{FREERTOS_KERNEL_PATH}")
    else()
        set(FREERTOS_KERNEL_PATH "/home/richard/Rasp_pico/FreeRTOS-Kernel")
    endif()
endif()

# 2. RP2350 專用的 FreeRTOS Port 路徑
set(FREERTOS_PORT_DIR ${FREERTOS_KERNEL_PATH}/portable/ThirdParty/GCC/RP2350_ARM_NTZ/non_secure)

set(FREERTOS_SRC
    ${FREERTOS_KERNEL_PATH}/tasks.c
    ${FREERTOS_KERNEL_PATH}/list.c
    ${FREERTOS_KERNEL_PATH}/queue.c
    ${FREERTOS_KERNEL_PATH}/timers.c
    ${FREERTOS_KERNEL_PATH}/event_groups.c
    ${FREERTOS_KERNEL_PATH}/stream_buffer.c
    ${FREERTOS_PORT_DIR}/port.c
    ${FREERTOS_PORT_DIR}/portasm.c
    ${FREERTOS_KERNEL_PATH}/portable/MemMang/heap_4.c
)

# 3. 定義執行檔
add_executable(pico2w_app
    main.c
    grove_rgb_lcd.c
    grove_temp_sensor.c
    ntp_client.c
    cwa_weather.c
    ${FREERTOS_SRC}
)

# 偵測是否已建立私密設定檔 secrets.h（未建立時會自動改用 secrets.h.example 進入 Demo 模式）
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/secrets.h")
    message(STATUS "Using user secrets.h")
    target_compile_definitions(pico2w_app PRIVATE HAS_USER_SECRETS=1)
else()
    message(WARNING "secrets.h not found! Falling back to secrets.h.example (LCD demo mode). Copy secrets.h.example to secrets.h and fill in Wi-Fi + CWA API key.")
endif()

# 4. Include 路徑
target_include_directories(pico2w_app PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${FREERTOS_KERNEL_PATH}/include
    ${FREERTOS_PORT_DIR}
)

target_link_libraries(pico2w_app
    pico_stdlib
    pico_multicore
    hardware_exception
    hardware_timer
    hardware_sync
    hardware_i2c
    hardware_adc
    pico_cyw43_arch_lwip_threadsafe_background
    pico_lwip_mbedtls
    pico_mbedtls
)

# 忽略 lwIP altcp_tls_mbedtls.c 內建的未使用回傳值警告
if(DEFINED PICO_LWIP_PATH)
    set_source_files_properties(
        ${PICO_LWIP_PATH}/src/apps/altcp_tls/altcp_tls_mbedtls.c
        PROPERTIES
        COMPILE_OPTIONS "-Wno-unused-result"
    )
endif()

# 5. 啟用 USB 輸出並產生 UF2
pico_enable_stdio_usb(pico2w_app 1)
pico_add_extra_outputs(pico2w_app)
