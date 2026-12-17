# Host tests of the knob's logic (no ESP-IDF, no LVGL): make -C tests/host
MAIN   := ../../knob_starter/main
CC     ?= cc
CFLAGS := -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
          -fsanitize=address,undefined -fno-sanitize-recover=all \
          -I$(MAIN) -Istub -I.
SRCS   := tests.c fake.c $(MAIN)/app.c $(MAIN)/feel.c $(MAIN)/group.c $(MAIN)/lines.c $(MAIN)/targets.c
RADAR  := radar_tests.c $(MAIN)/radar/radar_json.c $(MAIN)/radar/radar_model.c $(MAIN)/radar/radar_map.c \
          $(MAIN)/radar/radar_gfx.c $(MAIN)/radar/radar_types.c $(MAIN)/radar/radar_airlines.c $(MAIN)/radar/radar_wxmap.c $(MAIN)/radar/radar_prof.c

# The radar screen with LVGL itself: needs an LVGL v9.6.0 checkout (the web preview's, by default)
LVGL_DIR ?= ../../preview/.lvgl
LV_SRCS  := $(shell find $(LVGL_DIR)/src -name '*.c' 2>/dev/null)
LV_OBJS  := $(patsubst $(LVGL_DIR)/src/%.c,build/lvgl/%.o,$(LV_SRCS))
UI       := radar_ui_tests.c $(MAIN)/radar/radar_ui.c $(MAIN)/radar/radar_json.c $(MAIN)/radar/radar_model.c \
            $(MAIN)/radar/radar_map.c $(MAIN)/radar/radar_gfx.c $(MAIN)/radar/radar_types.c $(MAIN)/radar/radar_airlines.c $(MAIN)/radar/radar_wxmap.c $(MAIN)/radar/radar_prof.c \
            $(MAIN)/images/radar_cover.c \
            $(MAIN)/palette.c
LV_FLAGS := -DLV_CONF_INCLUDE_SIMPLE -Iui -I$(LVGL_DIR)

test: build/tests build/radar_tests build/battsim build/ota_tests
	./build/tests
	./build/radar_tests
	./build/battsim
	./build/ota_tests

sim: build/battsim
	./build/battsim -v

build/battsim: battsim.c $(MAIN)/batt_est.c $(MAIN)/batt_est.h $(MAIN)/battery_curve.h
	@mkdir -p build
	$(CC) $(CFLAGS) battsim.c $(MAIN)/batt_est.c -lm -o $@

build/tests: $(SRCS) $(wildcard *.h $(MAIN)/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(SRCS) -o $@

build/ota_tests: ota_tests.c $(MAIN)/ota_ver.c $(MAIN)/ota_ver.h
	@mkdir -p build
	$(CC) $(CFLAGS) ota_tests.c $(MAIN)/ota_ver.c -o $@

build/radar_tests: $(RADAR) $(wildcard $(MAIN)/radar/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(RADAR) -lm -o $@

ui: build/radar_ui_tests
	./build/radar_ui_tests

$(LVGL_DIR)/lvgl.h:
	@echo "no LVGL in $(LVGL_DIR): git clone --depth 1 -b v9.6.0 https://github.com/lvgl/lvgl.git $(LVGL_DIR)"; exit 1

build/lvgl/%.o: $(LVGL_DIR)/src/%.c ui/lv_conf.h
	@mkdir -p $(dir $@)
	@$(CC) -std=gnu11 -O1 -w $(LV_FLAGS) -c $< -o $@

build/fonts/%.o: $(MAIN)/fonts/%.c ui/lv_conf.h
	@mkdir -p $(dir $@)
	@$(CC) -std=gnu11 -O1 -w $(LV_FLAGS) -c $< -o $@

FONT_OBJS := $(patsubst $(MAIN)/fonts/%.c,build/fonts/%.o,$(wildcard $(MAIN)/fonts/*.c))

build/radar_ui_tests: $(LVGL_DIR)/lvgl.h $(UI) $(LV_OBJS) $(FONT_OBJS) $(wildcard $(MAIN)/radar/*.h) ui/esp_timer.h
	@echo "$(CC) ... $(UI) + LVGL + fonts -o $@"
	@$(CC) $(CFLAGS) $(LV_FLAGS) $(UI) $(LV_OBJS) $(FONT_OBJS) -lm -lpthread -o $@

clean:
	rm -rf build

.PHONY: test ui sim clean

# how well the model follows recorded traffic (tools/radar_record.py DIR): make motion REC=DIR
MOTION := radar_motion.c $(MAIN)/radar/radar_json.c $(MAIN)/radar/radar_model.c
build/radar_motion: $(MOTION) $(wildcard $(MAIN)/radar/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(MOTION) -lm -o $@
# the model as committed, to compare with: make motion-old REC=DIR
build/old/radar_model.c: $(MAIN)/radar/radar_model.c
	@mkdir -p build/old/radar
	git show HEAD:knob_starter/main/radar/radar_model.h > build/old/radar/radar_model.h
	cp build/old/radar/radar_model.h build/old/radar_model.h
	git show HEAD:knob_starter/main/radar/radar_model.c | sed -e 's/^static void reckon(/void rm_reckon(/' \
	  -e 's/^\( *\)reckon(a, now_ms/\1rm_reckon(a, now_ms/' > $@
build/radar_motion_old: radar_motion.c build/old/radar_model.c $(MAIN)/radar/radar_json.c
	$(CC) -Ibuild/old -I$(MAIN)/radar $(CFLAGS) radar_motion.c $(MAIN)/radar/radar_json.c build/old/radar_model.c -lm -o $@
motion-old: build/radar_motion_old
	for s in last first server; do ./build/radar_motion_old $(REC) --stamp $$s; done
motion: build/radar_motion
	for s in last first server; do ./build/radar_motion $(REC) --stamp $$s; done

.PHONY: motion motion-old
