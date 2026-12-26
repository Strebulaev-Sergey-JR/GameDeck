#!/usr/bin/env bash
# Builds Deviant's own engine for C# programs. Usage: clr.sh linux OUTPUT_FOLDER, on an ARM machine,
# or clr.sh windows OUTPUT_FOLDER for the library that games load
set -euo pipefail

TOOLCHAIN=llvm-mingw-20260721-ucrt-ubuntu-22.04-x86_64
TOOLCHAIN_SHA256=4a9fd7ac5bda8a0a514f33c4ad7864a76e58c56ed958be18221c5ca0ac0a2b10

target=$1
out=$(realpath -m "$2")
here=$(realpath "$(dirname "$0")/../native/clr")
objects=$(mktemp -d)
mkdir -p "$out"

# The way back of an exception follows the chain of frames, so every function keeps one.
flags=(-std=c++20 -O2 -g -march=armv8-a -fno-exceptions -fno-rtti -fno-omit-frame-pointer -mno-omit-leaf-frame-pointer -fno-strict-aliasing
  -fno-math-errno -mno-outline-atomics -fno-stack-protector -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)

# All files at once, and what each of them has to say in its own turn.
build() {
  local compiler=$1 source jobs=0
  shift
  for source in "$@"; do
    ( "$compiler" "${flags[@]}" -c -o "$objects/$(basename "$source" .cpp).o" "$source" > "$objects/$(basename "$source").log" 2>&1 || touch "$objects/failed" ) &
    jobs=$((jobs + 1))
    [ $((jobs % $(nproc))) = 0 ] && wait
  done
  wait
  cat "$objects"/*.log
  [ ! -e "$objects/failed" ]
}

case $target in
  linux)
    flags+=(-fPIC)
    build clang++ "$here"/src/*.cpp "$here"/test/run.cpp
    clang++ -rdynamic -pthread -o "$out/clr" "$objects"/*.o -ldl
    # As a library as well, for the program that calls it like a game's player.
    rm "$objects/run.o"
    clang++ -shared -pthread -o "$out/libclr.so" "$objects"/*.o -ldl
    clang++ -std=c++20 -O1 -g -pthread -o "$out/host" "$here/test/embed/host.cpp" -ldl
    clang++ -std=c++20 -O2 -shared -fPIC -o "$out/libnative.so" "$here/test/embed/plugin.cpp"
    ;;
  windows)
    work=${CLR_WORK:-$(mktemp -d)}
    mkdir -p "$work"
    if [ ! -d "$work/$TOOLCHAIN" ]; then
      curl -fsSL --retry 5 --retry-all-errors -o "$work/toolchain.tar.xz" "https://github.com/mstorsjo/llvm-mingw/releases/download/20260721/$TOOLCHAIN.tar.xz"
      echo "$TOOLCHAIN_SHA256  $work/toolchain.tar.xz" | sha256sum -c -
      tar -xJf "$work/toolchain.tar.xz" -C "$work"
      rm "$work/toolchain.tar.xz"
    fi
    export PATH="$work/$TOOLCHAIN/bin:$PATH"
    flags+=(-DUNICODE -D_WIN32_WINNT=0x0A00)
    build arm64ec-w64-mingw32-clang++ "$here"/src/*.cpp
    arm64ec-w64-mingw32-clang++ -shared -static -s -Wl,-u,_load_config_used -Wl,-Map="$out/engine.map" -o "$out/mono-2.0-bdwgc.dll" "$here/src/embed.def" "$objects"/*.o -lmingwex -lole32 -ladvapi32 -lws2_32
    # Wine takes a library for one of its own by this mark behind the header.
    printf 'Wine builtin DLL\0' | dd of="$out/mono-2.0-bdwgc.dll" bs=1 seek=64 conv=notrunc status=none
    arm64ec-w64-mingw32-clang++ -std=c++20 -O2 -static -s -municode -o "$out/clr-prepare.exe" "$here/prepare/main.cpp"
    # What calls it in a game is x64 code, and so are these.
    x86_64-w64-mingw32-clang++ -std=c++20 -O2 -static -o "$out/host.exe" "$here/test/embed/host.cpp"
    x86_64-w64-mingw32-clang++ -std=c++20 -O2 -static -s -o "$out/run.exe" "$here/test/embed/run.cpp"
    x86_64-w64-mingw32-clang++ -std=c++20 -O2 -static -s -o "$out/passes.exe" "$here/test/bench/passes.cpp"
    x86_64-w64-mingw32-clang++ -std=c++20 -O2 -static -s -o "$out/ending.exe" "$here/test/bench/ending.cpp"
    x86_64-w64-mingw32-clang++ -std=c++20 -O2 -shared -static -o "$out/native.dll" "$here/test/embed/plugin.cpp"
    ;;
  *) echo "what for?" >&2; exit 1 ;;
esac
ls -l "$out"
