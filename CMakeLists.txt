cmake_minimum_required(VERSION 3.22)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Release")
endif()

set(CMAKE_PROJECT_NAME k1cw)
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)

project(${CMAKE_PROJECT_NAME})
enable_language(C ASM)

find_package(Git QUIET)
set(BUILD_COMMIT "dev")
if(GIT_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/.git")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        OUTPUT_VARIABLE BUILD_COMMIT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(NOT BUILD_COMMIT)
        set(BUILD_COMMIT "dev")
    endif()
endif()

if(NOT VERSION_STRING)
    set(VERSION_STRING "v1.1.0")
endif()
if(NOT EDITION_STRING)
    set(EDITION_STRING "CW")
endif()
if(TARGET)
    set(EXE_NAME ${TARGET})
else()
    set(EXE_NAME "k1cw")
endif()

add_executable(${EXE_NAME})

add_subdirectory(Drivers)
add_subdirectory(Middlewares)
add_subdirectory(Core)
add_subdirectory(App)

target_link_libraries(${EXE_NAME} Core App)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_custom_target(check_printf_formats
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/cmake/check_printf_formats.py"
            --source-root "${CMAKE_SOURCE_DIR}/App"
    DEPENDS "${CMAKE_SOURCE_DIR}/cmake/check_printf_formats.py"
    COMMENT "Validating minimal printf formats"
    VERBATIM
)
add_dependencies(${EXE_NAME} check_printf_formats)

target_compile_definitions(${EXE_NAME} PRIVATE $<$<CONFIG:Debug>:DEBUG>)
target_link_libraries(${EXE_NAME} ${TOOLCHAIN_LINK_LIBRARIES})

if(ENABLE_LTO)
    target_compile_options(${EXE_NAME} PRIVATE -flto=auto)
    target_link_options(${EXE_NAME} PRIVATE -flto=auto)
    set_source_files_properties(${CMAKE_SOURCE_DIR}/App/driver/mb_flash.c
        PROPERTIES COMPILE_OPTIONS "-fno-lto")
endif()

target_link_options(${EXE_NAME} PRIVATE "-Wl,-Map=${EXE_NAME}.map")
set_target_properties(${EXE_NAME} PROPERTIES ADDITIONAL_CLEAN_FILES ${EXE_NAME}.map)
target_link_options(${EXE_NAME} PRIVATE -Wl,--no-warn-rwx-segment)

if(ENABLE_NO_HEAP)
    target_link_options(${EXE_NAME} PRIVATE "-Wl,--defsym=__min_heap_size=0")
endif()

if(ENABLE_FEAT_F4HWN_FW_ASSETS)
    target_link_options(${EXE_NAME} PRIVATE "-Wl,--build-id=md5")
endif()

if(ENABLE_FEAT_F4HWN_MULTIBOOT_OVERLAY)
    add_custom_command(
        TARGET ${EXE_NAME}
        POST_BUILD
        COMMAND ${CMAKE_COMMAND}
                "-DOBJDUMP=${CMAKE_OBJDUMP}"
                "-DELF=$<TARGET_FILE:${EXE_NAME}>"
                "-DMAP=${CMAKE_CURRENT_BINARY_DIR}/${EXE_NAME}.map"
                "-DBINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}"
                -P "${CMAKE_SOURCE_DIR}/cmake/check_mb_ramfunc.cmake"
        COMMENT "Checking multiboot RAM stub isolation"
        VERBATIM
    )
endif()

if(ENABLE_FEAT_F4HWN_FW_ASSETS)
    add_custom_command(
        TARGET ${EXE_NAME}
        POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary -R .fw_assets ${EXE_NAME}.elf ${EXE_NAME}.image.bin
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/cmake/pack_fw_assets.py"
                --elf ${EXE_NAME}.elf
                --image ${EXE_NAME}.image.bin
                --pack ${EXE_NAME}.assets.bin
                --out ${EXE_NAME}.bin
        COMMENT "Generating .bin package (firmware image + asset pack)"
        VERBATIM
    )
else()
    add_custom_command(
        TARGET ${EXE_NAME}
        POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary ${EXE_NAME}.elf ${EXE_NAME}.bin
        COMMENT "Generating .bin file"
    )
endif()

add_custom_command(
    TARGET ${EXE_NAME}
    POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O ihex -R .fw_assets ${EXE_NAME}.elf ${EXE_NAME}.hex
    COMMENT "Generating .hex file"
)
