#!/usr/bin/env bash
# Builds the web preview: knob_starter's ui.c + LVGL 9.6.0 -> web/knob.wasm.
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

SRCS=(port.c libc/libc.c ../knob_starter/main/ui.c ../knob_starter/main/app.c ../knob_starter/main/group.c ../knob_starter/main/lines.c ../knob_starter/main/targets.c)
for f in ../knob_starter/main/fonts/*.c; do SRCS+=("$f"); done
while IFS= read -r f; do SRCS+=("$f"); done < <(find "$LVGL_DIR/src" -name "*.c" | sort)

OBJS=()
pids=()
for src in "${SRCS[@]}"; do
    obj="$OUT/$(echo "$src" | sed 's#^\.\./##; s#^\./##; s#[/.]#_#g').o"
    OBJS+=("$obj")
    if [ ! -f "$obj" ] || [ "$src" -nt "$obj" ] || [ lv_conf.h -nt "$obj" ]; then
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

# Standalone page (wasm inlined as base64): opens from file:// or any static host.
base64 -w0 web/knob.wasm > "$OUT/knob.wasm.b64"
awk -v b64file="$OUT/knob.wasm.b64" '
    /\/\*WASM_INLINE\*\// { getline b < b64file; print "const WASM_B64 = \"" b "\";"; next }
    { print }' web/index.html > "$OUT/knob-preview.html"
echo "$OUT/knob-preview.html: standalone page"
