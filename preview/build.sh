#!/usr/bin/env bash
# Builds the web preview: knob_starter's ui.c and radar + LVGL 9.6.0 -> web/knob.wasm, and
# web/radar_map.bin beside it (the page loads it when the radar opens).
# Needs only clang and wasm-ld with the wasm32 target (apt: clang lld). No Emscripten.
#   ./build.sh            build (fetches LVGL v9.6.0 into .lvgl/ on first run)
#   LVGL_DIR=... ./build.sh   use an existing LVGL v9.6.0 checkout
set -euo pipefail
cd "$(dirname "$0")"

LVGL_DIR=${LVGL_DIR:-.lvgl}
if [ ! -f "$LVGL_DIR/lvgl.h" ]; then
    git clone --depth 1 -b v9.6.0 https://github.com/lvgl/lvgl.git "$LVGL_DIR"
fi
CC=${CC:-clang}
OUT=build
mkdir -p "$OUT"

CFLAGS=(
    --target=wasm32 -O2 -ffreestanding -nostdlib -fno-builtin-printf
    -isystem libc -I . -I "$LVGL_DIR" -I "$LVGL_DIR/include" -I ../knob_starter/main
    -DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE
    -Wno-incompatible-pointer-types-discards-qualifiers
)

RADAR=../knob_starter/main/radar
SRCS=(port.c radar_web.c radar_sim.c libc/libc.c libc/libm.c
      $RADAR/radar_ui.c $RADAR/radar_model.c $RADAR/radar_map.c $RADAR/radar_gfx.c $RADAR/radar_json.c $RADAR/radar_types.c $RADAR/radar_airlines.c $RADAR/radar_wxmap.c $RADAR/radar_prof.c
      ../knob_starter/main/ui.c ../knob_starter/main/palette.c ../knob_starter/main/app.c ../knob_starter/main/feel.c ../knob_starter/main/group.c ../knob_starter/main/lines.c ../knob_starter/main/targets.c)
for f in ../knob_starter/main/fonts/*.c ../knob_starter/main/images/*.c; do SRCS+=("$f"); done
while IFS= read -r f; do SRCS+=("$f"); done < <(find "$LVGL_DIR/src" -name "*.c" | sort)

# the newest of our headers: a struct that changed (radar_model.h) rebuilds everything that uses it
HDR=$(ls -t ../knob_starter/main/*.h ../knob_starter/main/radar/*.h ./*.h | head -1)
OBJS=()
pids=()
for src in "${SRCS[@]}"; do
    obj="$OUT/$(echo "$src" | sed 's#^\.\./##; s#^\./##; s#[/.]#_#g').o"
    OBJS+=("$obj")
    if [ ! -f "$obj" ] || [ "$src" -nt "$obj" ] || [ lv_conf.h -nt "$obj" ] || [ "$HDR" -nt "$obj" ]; then
        "$CC" "${CFLAGS[@]}" -c "$src" -o "$obj" &
        pids+=($!)
        if [ ${#pids[@]} -ge "$(nproc)" ]; then wait "${pids[0]}"; pids=("${pids[@]:1}"); fi
    fi
done
for p in "${pids[@]}"; do wait "$p"; done

"$CC" --target=wasm32 -nostdlib -O2 \
    -Wl,--no-entry -Wl,--strip-all -Wl,--gc-sections \
    -Wl,-z,stack-size=262144 -Wl,--initial-memory=4194304 -Wl,--max-memory=67108864 \
    "${OBJS[@]}" -o web/knob.wasm
echo "web/knob.wasm: $(wc -c < web/knob.wasm) bytes"
cp "$RADAR/radar_map.bin" web/radar_map.bin

# Standalone page (wasm and radar map inlined as base64): opens from file:// or any static host.
base64 -w0 web/knob.wasm > "$OUT/knob.wasm.b64"
base64 -w0 web/radar_map.bin > "$OUT/radar_map.bin.b64"
awk -v b64file="$OUT/knob.wasm.b64" -v mapfile="$OUT/radar_map.bin.b64" '
    /\/\*WASM_INLINE\*\// { getline b < b64file; print "const WASM_B64 = \"" b "\";"; next }
    /\/\*MAP_INLINE\*\// { getline m < mapfile; print "const MAP_B64 = \"" m "\";"; next }
    { print }' web/index.html > "$OUT/knob-preview.html"
echo "$OUT/knob-preview.html: standalone page"
