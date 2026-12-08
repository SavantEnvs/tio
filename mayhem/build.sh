#!/usr/bin/env bash
#
# mayhem/build.sh — build tio's fuzz targets and the normal tio binary that mayhem/test.sh runs.
#
#   1) build/test: upstream's own meson build, NORMAL flags -> build/test/src/tio (the test oracle).
#      It also generates config.h (BAUDRATE_CASES) and version.h, which the fuzz build reuses.
#   2) build/fuzz: every src/*.c except main.c, compiled with afl-clang-fast + $SANITIZER_FLAGS +
#      $DEBUG_FLAGS, linked with mayhem/harness/tio_fuzz.c into one AFL file-input binary per target:
#        /mayhem/tio_config  (config file: [include], GKeyFile, option parsers, pattern/%mN matching)
#        /mayhem/tio_cli     (command-line option parsing)
#        /mayhem/tio_stream  (bytes from the serial device -> output modes, timestamps, maps, log)
#      tio exit()s on every invalid option, so these are one-input-per-process targets (afl: true);
#      an AFL binary is its own reproducer, so there is no -standalone.
# Both build dirs live under build/, which upstream's .gitignore already ignores. Re-runnable offline.
set -euo pipefail

[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH
: "${SANITIZER_FLAGS=-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer}"
: "${DEBUG_FLAGS:=-g -gdwarf-3}"
: "${CC:=clang}" ; : "${CXX:=clang++}"
: "${AFL_CC:=afl-clang-fast}"
: "${MAYHEM_JOBS:=$(nproc)}"
: "${COVERAGE_FLAGS=}"
export SANITIZER_FLAGS DEBUG_FLAGS CC CXX MAYHEM_JOBS COVERAGE_FLAGS

cd "$SRC"

# 1) Upstream build, normal flags (the functional-test binary).
if [ ! -f build/test/build.ninja ]; then
  CFLAGS="$COVERAGE_FLAGS" LDFLAGS="$COVERAGE_FLAGS" meson setup build/test --buildtype=release
fi
ninja -C build/test -j"$MAYHEM_JOBS"
test -x build/test/src/tio

# 2) Sanitized, AFL-instrumented build of the project sources + harness.
DEFS=(-D_GNU_SOURCE -Wno-unused-result)
if grep -q TCGETS2 /usr/include/asm-generic/ioctls.h 2>/dev/null; then DEFS+=(-DHAVE_TERMIOS2); fi
if grep -q TIOCSRS485 /usr/include/asm-generic/ioctls.h 2>/dev/null; then DEFS+=(-DHAVE_RS485); fi
read -r -a PKG_CFLAGS <<< "$(pkg-config --cflags glib-2.0 lua5.4)"
read -r -a PKG_LIBS <<< "$(pkg-config --libs glib-2.0 lua5.4)"
read -r -a SAN <<< "$SANITIZER_FLAGS"
read -r -a DBG <<< "$DEBUG_FLAGS"
CFLAGS_FUZZ=(-std=gnu99 -O1 "${SAN[@]}" "${DBG[@]}" "${DEFS[@]}" -Ibuild/test/src -Isrc "${PKG_CFLAGS[@]}")

mkdir -p build/fuzz
OBJS=()
for src in src/*.c; do
  [ "$src" = src/main.c ] && continue
  obj="build/fuzz/$(basename "${src%.c}").o"
  "$AFL_CC" "${CFLAGS_FUZZ[@]}" -c "$src" -o "$obj"
  OBJS+=("$obj")
done
"$AFL_CC" "${CFLAGS_FUZZ[@]}" -c mayhem/lsan_off.c -o build/fuzz/lsan_off.o

for t in config:TIO_FUZZ_CONFIG cli:TIO_FUZZ_CLI; do
  name="tio_${t%%:*}"; def="${t#*:}"
  "$AFL_CC" "${CFLAGS_FUZZ[@]}" -D"$def" mayhem/harness/tio_fuzz.c "${OBJS[@]}" build/fuzz/lsan_off.o \
    "${PKG_LIBS[@]}" -lpthread -lm -o "/mayhem/$name"
done
# tio_stream: tio's own main() (renamed tio_main) driven over a pseudo-terminal "device".
"$AFL_CC" "${CFLAGS_FUZZ[@]}" -Dmain=tio_main -c src/main.c -o build/fuzz/main_tio.o
"$AFL_CC" "${CFLAGS_FUZZ[@]}" mayhem/harness/tio_stream_fuzz.c build/fuzz/main_tio.o "${OBJS[@]}" \
  build/fuzz/lsan_off.o "${PKG_LIBS[@]}" -lutil -lpthread -lm -o /mayhem/tio_stream
ls -l /mayhem/tio_config /mayhem/tio_cli /mayhem/tio_stream
