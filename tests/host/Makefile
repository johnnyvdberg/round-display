# Host tests of the knob's logic (no ESP-IDF, no LVGL): make -C tests/host
MAIN   := ../../knob_starter/main
CC     ?= cc
CFLAGS := -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
          -fsanitize=address,undefined -fno-sanitize-recover=all \
          -I$(MAIN) -Istub -I.
SRCS   := tests.c fake.c $(MAIN)/app.c $(MAIN)/group.c $(MAIN)/lines.c $(MAIN)/targets.c
RADAR  := radar_tests.c $(MAIN)/radar/radar_json.c $(MAIN)/radar/radar_model.c $(MAIN)/radar/radar_map.c \
          $(MAIN)/radar/radar_gfx.c

test: build/tests build/radar_tests
	./build/tests
	./build/radar_tests

build/tests: $(SRCS) $(wildcard *.h $(MAIN)/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(SRCS) -o $@

build/radar_tests: $(RADAR) $(wildcard $(MAIN)/radar/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(RADAR) -lm -o $@

clean:
	rm -rf build

.PHONY: test clean
