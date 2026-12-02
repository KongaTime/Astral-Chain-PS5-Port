#!/usr/bin/env bash
set -euo pipefail

[[ $# == 2 ]] || { echo "usage: $0 INPUT_ELF OUTPUT_EBOOT" >&2; exit 2; }
: "${PS5_VULKAN_DIR:?Set PS5_VULKAN_DIR}"
: "${PS5_PAYLOAD_SDK:?Set PS5_PAYLOAD_SDK}"
: "${PS5_RUNTIME_LINK_ARGS:?Set PS5_RUNTIME_LINK_ARGS}"
tool="$PS5_VULKAN_DIR/build/host/ps5-native-tool"
stage=$(mktemp -d)
trap 'rm -f -- "$stage/title.elf"; rmdir -- "$stage"' EXIT

# The application imports AGC from the system. Use the same stubs as its link.
mapfile -t stubs < <(python3 - "$PS5_RUNTIME_LINK_ARGS" <<'PY'
import pathlib
import shlex
import sys
arguments = shlex.split(pathlib.Path(sys.argv[1]).read_text())
for name in ("libSceAgc.so", "libSceAgcDriver.so"):
    matches = [arg for arg in arguments if pathlib.Path(arg).name == name]
    if len(matches) != 1:
        sys.exit("Expected one link stub for " + name)
    print(matches[0])
PY
)
[[ ${#stubs[@]} == 2 ]] || { echo "AGC link stubs are missing" >&2; exit 2; }
"$tool" link --in "$1" --out "$stage/title.elf" \
    --stub-dir "$PS5_PAYLOAD_SDK/target/lib" --stub "${stubs[0]}" --stub "${stubs[1]}" \
    --module-sdk 0x02000009 --companion-sdk 0x08050001 --file-name eboot.elf
"$tool" self --sign --in "$stage/title.elf" --out "$2" --magic 0x1D3D154F
"$tool" self --inspect --file "$2"
