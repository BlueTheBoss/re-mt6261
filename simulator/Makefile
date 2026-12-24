# Host simulator: compiles the real firmware UI sources against stub
# HALs and renders screenshots of the panel (see README.md).
# `./run_sim` also captures frame sequences (00_boot_*, 29_deck_glide_*,
# 30_settings_in_*, 32_list_glide_*: one PPM+JSON per frame, 40 ms apart
# except boot at 200 ms) so motion can be inspected frame by frame.
CC      := gcc
CFLAGS  := -std=c99 -O1 -g -Wall -Wextra -DFLASH_BUILD -DAUDIO_PCM_HOST_SIM -DUI_HOST_SIM \
           -I../firmware -I../firmware/kernel/include
SRCS    := main.c stubs.c \
           ../firmware/hal/audio_pcm.c \
           ../firmware/services/audio_wav.c \
           ../firmware/services/inflate.c \
           ../firmware/services/img_dec.c \
           ../firmware/services/ui_core.c \
           ../firmware/services/ui_input.c \
           ../firmware/services/ui_power.c \
           ../firmware/services/ui_shell.c \
           ../firmware/services/widgets.c \
           ../firmware/services/popup.c \
           ../firmware/services/bus.c \
           ../firmware/services/settings.c \
           ../firmware/services/scene.c \
           ../firmware/apps/apps.c ../firmware/apps/app_calc.c \
           ../firmware/apps/app_clock.c ../firmware/apps/app_calendar.c \
           ../firmware/apps/app_games.c ../firmware/apps/app_auth.c \
           ../firmware/apps/app_sysmon.c ../firmware/apps/app_files.c \
           ../firmware/apps/app_reader.c ../firmware/apps/app_photos.c \
           ../firmware/apps/app_music.c \
           ../firmware/apps/app_phonebook.c ../firmware/apps/app_notes.c \
           ../firmware/apps/app_meditation.c ../firmware/services/store.c \
           ../firmware/services/store_sd.c \
           ../firmware/services/sha1.c ../firmware/services/auth2fa.c \
           ../firmware/services/alarm.c ../firmware/services/pomodoro.c \
           ../firmware/services/sci_math.c

all: run_sim

HEADERS := $(wildcard *.h ../firmware/*.h ../firmware/hal/*.h ../firmware/services/*.h \
                      ../firmware/apps/*.h ../firmware/kernel/include/*.h)

run_sim: $(SRCS) $(HEADERS)
	$(CC) $(CFLAGS) $(SRCS) -o run_sim

check: run_sim
	./run_sim

run: check
	python3 render.py out

clean:
	rm -f run_sim out/*.ppm out/*.json out/*.png out/index.html

.PHONY: all check run clean
