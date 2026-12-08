# Host tests of the knob's logic (no ESP-IDF, no LVGL): make -C tests/host
MAIN   := ../../knob_starter/main
CC     ?= cc
CFLAGS := -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
          -fsanitize=address,undefined -fno-sanitize-recover=all \
          -I$(MAIN) -Istub -I.
SRCS   := tests.c fake.c $(MAIN)/app.c $(MAIN)/group.c $(MAIN)/lines.c $(MAIN)/targets.c

test: build/tests
	./build/tests

build/tests: $(SRCS) $(wildcard *.h $(MAIN)/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(SRCS) -o $@

clean:
	rm -rf build

.PHONY: test clean
