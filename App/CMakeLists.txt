add_library(App INTERFACE)
target_include_directories(App INTERFACE .)
target_link_libraries(App INTERFACE PY32F071_Driver)
target_compile_definitions(App INTERFACE PRINTF_INCLUDE_CONFIG_H)

target_sources(App INTERFACE
    compact_div.S
    board.c
    bitmaps.c
    font.c
    fw_assets.c
    misc.c
    scheduler.c
    version.c
    main.c
    external/printf/printf.c

    # Drivers (mb_flash.c is upstream protected)
    driver/backlight.c
    driver/bk4829.c
    driver/crc.c
    driver/eeprom_compat.c
    driver/gpio.c
    driver/keyboard.c
    driver/mb_flash.c
    driver/py25q16.c
    driver/st7565.c
    driver/system.c
    driver/systick.c

    # Helpers (boot.c is upstream protected)
    helper/battery.c
    helper/boot.c

    # Pure CW Core
    cw/morse_tables.c
    cw/cw_storage.c
    cw/cw_audio.c
    cw/cw_rx_dsp.c
    cw/cw_keyer.c
    cw/cw_decoder.c
    cw/cw_rf.c

    # Extensive Morse Trainer & QSO Bot
    trainer/cw_corpora.c
    trainer/morse_player.c
    trainer/morse_trainer.c
    trainer/qso_bot.c

    # UI (multiboot.c is upstream protected)
    ui/battery.c
    ui/helper.c
    ui/multiboot.c
    ui/ui.c
    ui/ui_trx.c
    ui/ui_menu.c
    ui/ui_trainer.c
)

target_compile_definitions(App INTERFACE
    "VERSION_STRING=\"${VERSION_STRING}\""
    "VERSION_STRING_1=\"K1-CW\""
    "VERSION_STRING_2=\"${VERSION_STRING}\""
    "DISPLAY_VERSION_STRING_2=\"${VERSION_STRING}\""
    "AUTHOR_STRING_1=\"K1-CW\""
    "AUTHOR_STRING_2=\"CW SUITE\""
    "BUILD_COMMIT=\"${BUILD_COMMIT}\""
    "EDITION_STRING=\"${EDITION_STRING}\""
)

if(ENABLE_USB)
    target_link_libraries(App INTERFACE CherryUSB)
    target_compile_definitions(App INTERFACE ENABLE_USB)
    target_include_directories(App INTERFACE usb)
    target_sources(App INTERFACE
        driver/vcp.c
        usb/usbd_cdc_if.c
        usb/usb_proto.c
    )
endif()

macro(enable_def flag)
    if(${flag})
        target_compile_definitions(App INTERFACE ${flag})
    endif()
endmacro()

enable_def(ENABLE_SWD)
enable_def(ENABLE_SMALL_BOLD)
enable_def(ENABLE_FEAT_F4HWN)
enable_def(ENABLE_FEAT_F4HWN_CTR)
enable_def(ENABLE_FEAT_F4HWN_INV)
enable_def(ENABLE_FEAT_F4HWN_MULTIBOOT)
enable_def(ENABLE_FEAT_F4HWN_MULTIBOOT_HOT_CFG)
enable_def(ENABLE_FEAT_F4HWN_MULTIBOOT_OVERLAY)
enable_def(ENABLE_FEAT_F4HWN_FW_ASSETS)
