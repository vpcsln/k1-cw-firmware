CC      = gcc
CFLAGS  = -std=gnu11 -Wall -Wextra -Werror -O2 -DHOST_TEST -DENABLE_SMALL_BOLD -DENABLE_FEAT_F4HWN -DENABLE_FEAT_F4HWN_FW_ASSETS -I../App

COMMON_SRC = \
	host_stubs.c \
	../App/misc.c \
	../App/version.c \
	../App/bitmaps.c \
	../App/font.c \
	../App/external/printf/printf.c \
	../App/cw/morse_tables.c \
	../App/cw/cw_storage.c \
	../App/cw/cw_audio.c \
	../App/cw/cw_rx_dsp.c \
	../App/cw/cw_keyer.c \
	../App/cw/cw_decoder.c \
	../App/trainer/cw_corpora.c \
	../App/trainer/morse_player.c \
	../App/trainer/morse_trainer.c \
	../App/trainer/qso_bot.c \
	../App/ui/battery.c \
	../App/ui/helper.c \
	../App/ui/ui.c \
	../App/ui/ui_trx.c \
	../App/ui/ui_menu.c \
	../App/ui/ui_trainer.c

.PHONY: all test shots clean

all: test shots

build/test_main: test_main.c $(COMMON_SRC)
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ test_main.c $(COMMON_SRC) -lm

build/render_ui_shots: render_ui_shots.c $(COMMON_SRC)
	@mkdir -p build screenshots
	$(CC) $(CFLAGS) -o $@ render_ui_shots.c $(COMMON_SRC) -lm

test: build/test_main
	./build/test_main

shots: build/render_ui_shots
	./build/render_ui_shots

clean:
	rm -rf build screenshots
