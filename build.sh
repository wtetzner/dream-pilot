#!/usr/bin/env bash
set -eo pipefail

root=$(cd -- "$(dirname -- "$0")" && pwd)
make_command=${1:-make}
target=${2:-all}
source_kos="$root/kos"
build="$root/build"
export TMPDIR="$build/tmp"
mkdir -p "$TMPDIR"

if [[ ! -f "$source_kos/env/environ_base.sh" ]]; then
    git -C "$root" submodule update --init -- kos
fi

# Both upstream builds write beside their sources. Use the checked-out KOS
# commit for each build tree and select its default stable toolchain profiles.
revision=$(git -C "$source_kos" rev-parse HEAD)
export KOS_BASE="$build/kos-$revision"
tools="$build/toolchains/$revision"
export KOS_CC_BASE="$tools/sh-elf" KOS_CC_PREFIX=sh-elf
export DC_ARM_BASE="$tools/arm-eabi" DC_ARM_PREFIX=arm-eabi

extract_sources() {
    local directory=$1
    shift
    if [[ ! -f "$directory/.sources-extracted" ]]; then
        mkdir -p "$directory"
        git -C "$source_kos" archive --format=tar "$revision" "$@" | tar -xf - -C "$directory"
        touch "$directory/.sources-extracted"
    fi
}

build_toolchain() {
    local platform=$1
    local prefix=$2
    local triple=$3
    local workspace="$build/kos-chain/$revision/$platform"
    local compiler="$prefix/bin/$triple-gcc"
    if [[ ! -f "$prefix/.built" || ! -x "$compiler" ]]; then
        extract_sources "$workspace" utils/kos-chain include
        "$make_command" -C "$workspace/utils/kos-chain" build \
            "platform=$platform" "toolchain_path=$prefix" \
            DESTDIR= enable_cpp=0 enable_objc=0 enable_objcpp=0 disable_nls=1 verbose=0
        touch "$prefix/.built"
    fi
    if [[ "$("$compiler" -dumpmachine)" != "$triple" ]]; then
        echo "Expected $triple GCC at $compiler." >&2
        exit 1
    fi
}

if [[ "$target" == toolchain ]]; then
    build_toolchain dreamcast "$KOS_CC_BASE" "$KOS_CC_PREFIX"
    build_toolchain aica "$DC_ARM_BASE" "$DC_ARM_PREFIX"
    exit 0
fi

extract_sources "$KOS_BASE"
export KOS_ARCH=dreamcast KOS_SUBARCH=pristine KOS_TOOLCHAIN=gcc
export KOS_PORTS="$build/kos-ports"
export KOS_GENROMFS="$KOS_BASE/utils/genromfs/genromfs"
export DC_TOOLS_BASE="$tools/bin"
export KOS_MAKE="$make_command" KOS_SH4_PRECISION="-m4-single"
export KOS_INC_PATHS= KOS_CPPFLAGS= KOS_LDFLAGS= KOS_AFLAGS= DC_ARM_LDFLAGS=
export KOS_CFLAGS="-O2 -fno-PIC -fno-PIE -fomit-frame-pointer"
export PATH="$KOS_BASE/utils/build_wrappers:$KOS_CC_BASE/bin:$DC_ARM_BASE/bin:$PATH"
source "$KOS_BASE/env/environ_base.sh"

# Build the KOS kernel and the host utilities used by this project.
if [[ ! -f "$KOS_BASE/.kernel-built" ||
      ! -f "$KOS_BASE/lib/dreamcast/libkallisti.a" ]]; then
    "$make_command" -C "$KOS_BASE/utils/bin2c"
    "$make_command" -C "$KOS_BASE/utils/genromfs"
    "$make_command" -C "$KOS_BASE/utils/scramble"
    "$make_command" -C "$KOS_BASE/kernel"
    touch "$KOS_BASE/.kernel-built"
fi

mkdir -p "$KOS_BASE/addons/lib/$KOS_ARCH"
"$make_command" -C "$KOS_BASE/addons/libppp"

for unit in transfer vmu_target gdemu gdrom_command disc_boot receiver_ui receiver_ui_render receiver_font receiver_clock receiver_ntp receiver_timezones receiver_settings; do
    kos-cc -std=gnu17 -Wextra -Werror -c "$root/dreamcast/src/$unit.c" -o "$build/$unit.o"
done
kos-cc -o "$build/dream-pilot.elf" "$build/transfer.o" "$build/vmu_target.o" "$build/gdemu.o" "$build/gdrom_command.o" "$build/disc_boot.o" \
    "$build/receiver_ui.o" "$build/receiver_ui_render.o" "$build/receiver_font.o" \
    "$build/receiver_clock.o" "$build/receiver_ntp.o" "$build/receiver_timezones.o" "$build/receiver_settings.o" -lppp
kos-objcopy -O binary "$build/dream-pilot.elf" "$build/dream-pilot.bin"
"$KOS_BASE/utils/scramble/scramble" "$build/dream-pilot.bin" "$build/1ST_READ.BIN"
printf 'Built %s\n' "$build/dream-pilot.elf"
