#!/usr/bin/env bash
# Builds Deviant's own Direct3D for Windows programs. Usage: d3d.sh OUTPUT_FOLDER ARCHITECTURE...
# with arm64ec (64-bit games on a phone), i386 (32-bit games) and x86_64 (for the tests).
set -euo pipefail

TOOLCHAIN=llvm-mingw-20260721-ucrt-ubuntu-22.04-x86_64
TOOLCHAIN_SHA256=4a9fd7ac5bda8a0a514f33c4ad7864a76e58c56ed958be18221c5ca0ac0a2b10
VULKAN_HEADERS=234c4b7370a8ea3239a214c9e871e4b17c89f4ab
SPIRV_HEADERS=8b246ff75c6615ba4532fe4fde20f1be090c3764

out=$(realpath -m "$1")
shift
here=$(realpath "$(dirname "$0")/../native/d3d")
work=${D3D_WORK:-$(mktemp -d)}
mkdir -p "$work"
cd "$work"

if [ ! -d "$TOOLCHAIN" ]; then
  curl -fsSL --retry 5 --retry-all-errors -o toolchain.tar.xz "https://github.com/mstorsjo/llvm-mingw/releases/download/20260721/$TOOLCHAIN.tar.xz"
  echo "$TOOLCHAIN_SHA256  toolchain.tar.xz" | sha256sum -c -
  tar -xJf toolchain.tar.xz
  rm toolchain.tar.xz
fi
headers() {
  [ -d "$1" ] && return
  git init -q "$1"
  git -C "$1" fetch -q --depth 1 "https://github.com/KhronosGroup/$1" "$2"
  git -C "$1" checkout -q FETCH_HEAD
}
headers Vulkan-Headers "$VULKAN_HEADERS"
headers SPIRV-Headers "$SPIRV_HEADERS"
export PATH="$work/$TOOLCHAIN/bin:$PATH"

warnings=(-Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-non-virtual-dtor -Wno-delete-non-abstract-non-virtual-dtor)
common=(-std=c++20 -O3 -fno-exceptions -fno-rtti -ffunction-sections -fdata-sections -fno-math-errno
  -DUNICODE -D_WIN32_WINNT=0x0A00 "${warnings[@]}" -isystem "$work/Vulkan-Headers/include" -isystem "$work/SPIRV-Headers/include")

build() {
  local triple=$1 folder=$2
  shift 2
  local objects="$work/objects-$folder" failed=0 source
  rm -rf "$objects"
  mkdir -p "$objects/8" "$objects/9" "$out/$folder"
  # Every file is tried, so that one run tells all that is wrong.
  printf '%s\0' "$here"/src/*.cpp "$here"/src9/*.cpp "$here"/src8/*.cpp | xargs -0 -P "$(nproc)" -I{} sh -c '
    name=$(basename "$1" .cpp); shift
    objects=$1; shift
    "$@" -c -o "$objects/$name.o" 2> "$objects/$name.log" || echo "$name" >> "$objects/failed"
  ' sh {} "$objects" "$triple-clang++" "${common[@]}" "$@" {}
  for source in "$objects"/*.log; do
    [ -s "$source" ] || continue
    echo "== $(basename "$source" .log)"
    grep -E -A6 'error:|warning:' "$source" | head -n 400
  done
  if [ -e "$objects/failed" ]; then
    echo "Not built for $folder: $(tr '\n' ' ' < "$objects/failed")"
    return 1
  fi
  local version
  for version in 8 9; do
    for source in "$here/src$version"/*.cpp; do
      mv "$objects/$(basename "$source" .cpp).o" "$objects/$version/"
    done
  done
  local link=("$triple-clang++" "$@" -shared -static -s -Wl,--gc-sections,--enable-stdcall-fixup,--kill-at)
  "${link[@]}" -o "$out/$folder/dxgi.dll" "$here/src/dxgi.def" "$objects"/{dxgi,chip,com,vk,log,ready}.o -luser32
  "$triple-clang++" "${common[@]}" "$@" -shared -static -s -Wl,--enable-stdcall-fixup,--kill-at -o "$out/$folder/d3d10core.dll" "$here"/src10/d3d10core.{def,cpp}
  "${link[@]}" -o "$out/$folder/d3d11.dll" "$here/src/d3d11.def" \
    $(ls "$objects"/*.o | grep -v '/dxgi\.o$') -luser32
  # The same engine draws for Direct3D 9, inside a library of its own, and for 8 by way of 9.
  "${link[@]}" -o "$out/$folder/d3d9.dll" "$here/src9/d3d9.def" "$objects"/9/*.o \
    $(ls "$objects"/*.o | grep -v '/dxgi\.o$') -luser32 -lgdi32
  "${link[@]}" -o "$out/$folder/d3d8.dll" "$here/src8/d3d8.def" \
    $(ls "$objects"/*.o "$objects"/[89]/*.o | grep -v '/dxgi\.o$\|/d3d9\.o$') -luser32 -lgdi32
}

for architecture in "$@"; do
  case $architecture in
    arm64ec) build arm64ec-w64-mingw32 aarch64-windows -march=armv8-a ;;
    i386) build i686-w64-mingw32 i386-windows -march=nocona -mfpmath=sse -mstackrealign ;;
    x86_64) build x86_64-w64-mingw32 x86_64-windows -march=x86-64-v2 ;;
    *) echo "unknown architecture $architecture"; exit 2 ;;
  esac
done
ls -l "$out"/*
