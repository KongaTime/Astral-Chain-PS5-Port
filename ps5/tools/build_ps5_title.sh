#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
upstream=${UPSTREAM_DIR:-"$root/upstream"}
build=${PS5_BUILD_DIR:-"$root/build-ps5"}

fail() {
    printf 'error: %s\n' "$*" >&2
    exit 2
}

[[ -f "$upstream/runtime/main.c" ]] || fail "Astral Chain upstream checkout is missing at $upstream"
[[ -n ${PS5_PAYLOAD_SDK:-} ]] || fail "Set PS5_PAYLOAD_SDK to a PS5 cross-toolchain installed on this host"
[[ -n ${PS5_VULKAN_DIR:-} ]] || fail "Set PS5_VULKAN_DIR to the PS5_Vulkan checkout"
[[ -n ${RADV_ARCHIVE:-} && -s ${RADV_ARCHIVE:-} ]] || fail "Set RADV_ARCHIVE to the built PS5 RADV archive"
[[ -n ${PS5_RUNTIME_LINK_ARGS:-} && -s ${PS5_RUNTIME_LINK_ARGS:-} ]] ||
    fail "Set PS5_RUNTIME_LINK_ARGS to an LLD response file for the target link"

cc=${PS5_CC:-"$PS5_PAYLOAD_SDK/bin/prospero-clang"}
cxx=${PS5_CXX:-"$PS5_PAYLOAD_SDK/bin/prospero-clang++"}
lld=${PS5_LLD:-"$PS5_PAYLOAD_SDK/bin/prospero-lld"}
recipe="$PS5_VULKAN_DIR/tools/radv-link.sh"
app_symbols="$PS5_VULKAN_DIR/tooling/native/app-symbols.map"
packager=${PS5_TITLE_PACKAGER:-"$root/ps5/tools/package_ps5_title.sh"}

for tool in "$cc" "$cxx" "$lld"; do
    [[ -x "$tool" ]] || fail "Missing PS5 compiler or linker: $tool"
done
[[ -r "$recipe" ]] || fail "Missing RADV link recipe: $recipe"
[[ -r "$app_symbols" ]] || fail "Missing RADV application symbol map: $app_symbols"
if [[ -n "$packager" ]]; then
    command -v -- "$packager" >/dev/null || fail "Title packager is not executable: $packager"
    [[ -n ${PS5_GENERATED_DIR:-} ]] || fail "Title packaging requires the compiled game runtime"
fi

cmake_args=(
    -DCMAKE_SYSTEM_NAME=Generic
    -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY
    -DCMAKE_C_COMPILER="$cc" -DCMAKE_CXX_COMPILER="$cxx"
    -DUPSTREAM_DIR="$upstream" -DPS5_VULKAN_DIR="$PS5_VULKAN_DIR"
    -DVULKAN_HEADERS_DIR="${VULKAN_HEADERS_DIR:-VULKAN_HEADERS_DIR-NOTFOUND}"
    -DSDL3_HEADERS_DIR="${SDL3_HEADERS_DIR:-SDL3_HEADERS_DIR-NOTFOUND}"
    -DVMA_INCLUDE_DIR="${VMA_INCLUDE_DIR:-VMA_INCLUDE_DIR-NOTFOUND}" -DPS5_BUILD=ON
    -DPS5_GENERATED_DIR="${PS5_GENERATED_DIR:-}"
    -DPS5_LAUNCHER_TEST_CONTROL="${PS5_LAUNCHER_TEST_CONTROL:-OFF}"
)
targets=(ac_ps5_platform ac_ps5_extract)
if [[ -n ${PS5_GENERATED_DIR:-} ]]; then
    [[ -n ${VULKAN_HEADERS_DIR:-} ]] || fail "Set VULKAN_HEADERS_DIR for static Vulkan dispatch generation"
    [[ -n ${PS5_BUILD_HEADERS_DIR:-} ]] || fail "Set PS5_BUILD_HEADERS_DIR for the runtime build"
    [[ -n ${PS5_LIFTED_ARCHIVE:-} && -s ${PS5_LIFTED_ARCHIVE:-} ]] ||
        fail "Set PS5_LIFTED_ARCHIVE to the output of build_ps5_lift.py"
    cmake_args+=(
        -DPS5_BUILD_HEADERS_DIR="$PS5_BUILD_HEADERS_DIR"
        -DOPUS_INCLUDE_DIR="${OPUS_INCLUDE_DIR:-OPUS_INCLUDE_DIR-NOTFOUND}"
        -DZSTD_INCLUDE_DIR="${ZSTD_INCLUDE_DIR:-ZSTD_INCLUDE_DIR-NOTFOUND}"
    )
    targets+=(ac_ps5_runtime)
fi
cmake -S "$root" -B "$build" "${cmake_args[@]}"
cmake --build "$build" --target "${targets[@]}" --parallel

game_inputs=()
if [[ -n ${PS5_GENERATED_DIR:-} ]]; then
    python3 "$root/ps5/tools/gen_vk_trampolines.py" --nm "$PS5_PAYLOAD_SDK/bin/llvm-nm" \
        --header "$VULKAN_HEADERS_DIR/vulkan/vulkan_core.h" --out "$build/vk-dispatch.c" \
        "$build/libac_ps5_platform.a" "$build/libac_ps5_runtime.a"
    "$cc" -std=gnu11 -O2 -fPIC -I"$VULKAN_HEADERS_DIR" -c "$build/vk-dispatch.c" -o "$build/vk-dispatch.o"
    game_inputs=("$build/vk-dispatch.o" --whole-archive "$build/libac_ps5_runtime.a" --no-whole-archive
                 "$PS5_LIFTED_ARCHIVE")
fi

source "$recipe"
radv_link_recipe "$PS5_VULKAN_DIR" "$PS5_PAYLOAD_SDK" "$RADV_ARCHIVE"

output="$build/astralchain_ps5.elf"
tmp=$(mktemp "$output.XXXXXX")
trap 'rm -f -- "$tmp"' EXIT
"$lld" "${radv_linker_script[@]}" --eh-frame-hdr "${radv_link_flags[@]}" \
    --version-script "$app_symbols" --exclude-libs=ALL --no-undefined -e _start -o "$tmp" \
    --start-group "${game_inputs[@]}" "$build/libac_ps5_platform.a" "$build/ps5/vendor/hactool/libac_ps5_extract.a" "@$PS5_RUNTIME_LINK_ARGS" --end-group \
    "${radv_link_inputs[@]}"
[[ -s "$tmp" ]] || fail "Linker returned an empty executable"
mv -f -- "$tmp" "$output"
printf 'Linked development ELF at %s\n' "$output"

if [[ -n "$packager" ]]; then
    title_dir="$root/dist/PPSA99430"
    mkdir -p -- "$title_dir"
    stage=$(mktemp -d "$title_dir/.package.XXXXXX")
    trap 'rm -f -- "$stage/eboot.bin"; rmdir -- "$stage"' EXIT
    "$packager" "$output" "$stage/eboot.bin"
    [[ -f "$stage/eboot.bin" && ! -L "$stage/eboot.bin" && -s "$stage/eboot.bin" ]] ||
        fail "Title packager did not produce an executable"
    if cmp -s -- "$output" "$stage/eboot.bin"; then
        fail "Title packager returned an unchanged development ELF"
    fi
    mkdir -p -- "$title_dir/sce_sys" "$title_dir/sce_module"
    python3 "$root/ps5/tools/build_launcher_assets.py" --out "$title_dir/assets" \
        --romfs-index "${PS5_ROMFS_INDEX:-$title_dir/data/romfs/romfs-index.bin}"
    cp -- "$root/sce_sys/param.json" "$title_dir/sce_sys/param.json"
    cp -- "$root/sce_sys/icon0.png" "$title_dir/sce_sys/icon0.png"
    if [[ ! -e "$title_dir/astralchain.ini" ]]; then
        cp -- "$root/ps5/astralchain.ini" "$title_dir/astralchain.ini"
    fi
    (cd "$PS5_VULKAN_DIR/runtime" && sha256sum --check --strict libc.prx.sha256)
    "$PS5_VULKAN_DIR/build/host/ps5-native-tool" self --inspect --file "$PS5_VULKAN_DIR/runtime/libc.prx" >/dev/null
    cp -- "$PS5_VULKAN_DIR/runtime/libc.prx" "$title_dir/sce_module/libc.prx"
    mv -fT -- "$stage/eboot.bin" "$title_dir/eboot.bin"
    printf 'Packaged title executable at %s\n' "$title_dir/eboot.bin"
fi
