#!/usr/bin/env bash
# 用 c3c 只做编译（C3 + C 源 -> COFF .obj），再用独立 llvm-mingw 链接。
# 不使用 zig / zig cc，也不使用 MSVC SDK。
set -euo pipefail

cd "$(dirname "$0")"

MINGW=${MINGW:-/opt/mingw/bin/x86_64-w64-mingw32-gcc}
VCPKG_LIB=${VCPKG_LIB:-/opt/vcpkg/installed/x64-mingw-dynamic-release/lib}
OBJ_DIR=build/obj/mingw-x64
OUT_DIR=../zig-out-x64/bin
OUT_EXE="$OUT_DIR/winprobe-c3.exe"
C3C_LOG=build/c3c-output.txt

mkdir -p "$OBJ_DIR" "$OUT_DIR"

echo "== c3c build (compile only) =="
c3c build winprobe_c3 --obj-out "$OBJ_DIR" --print-output > "$C3C_LOG"

# 提取 c3c 实际产出的对象文件清单（标记块之间的每一行）。
objs=()
in_list=0
while IFS= read -r line; do
  case "$line" in
    '# output-files-begin') in_list=1 ;;
    '# output-files-end') in_list=0 ;;
    *)
      if [ "$in_list" = 1 ] && [ -n "$line" ]; then
        objs+=("$line")
      fi
      ;;
  esac
done < "$C3C_LOG"

if [ "${#objs[@]}" -eq 0 ]; then
  echo "error: c3c produced no object files" >&2
  cat "$C3C_LOG" >&2
  exit 1
fi
echo "== ${#objs[@]} object files =="

echo "== link with llvm-mingw =="
"$MINGW" -municode -o "$OUT_EXE" "${objs[@]}" \
  -L"$VCPKG_LIB" \
  -lgc -levent_core -levent_extra -lminhook.x64 \
  -lws2_32 -lmswsock -ldbghelp \
  -Wl,-Bstatic -lpthread -Wl,-Bdynamic

echo "== built $OUT_EXE =="
ls -l "$OUT_EXE"
