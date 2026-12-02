#!/usr/bin/env python3
"""Cross-compile previously lifted Astral Chain sources with a PS5 compiler."""

import argparse
import hashlib
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--upstream", type=Path, default=Path(__file__).resolve().parents[2] / "upstream")
    parser.add_argument("--prepared", type=Path, required=True, help="verified extracted/v101 folder")
    parser.add_argument("--generated", type=Path, required=True, help="v101 output of upstream/recomp/gen.py")
    parser.add_argument("--out", type=Path, required=True, help="directory for target objects and RomFS metadata")
    parser.add_argument("--cc", type=Path, required=True)
    parser.add_argument("--ar", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()

    upstream, prepared, generated, out = (
        p.resolve() for p in (args.upstream, args.prepared, args.generated, args.out)
    )
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if not (prepared / "romfs" / "index.json").is_file():
        parser.error("--prepared must contain the verified RomFS index")
    if not (generated / "layout.json").is_file():
        parser.error("--generated must contain layout.json")
    for tool in (args.cc, args.ar):
        if not tool.is_file():
            parser.error(f"tool not found: {tool}")
    ninja = shutil.which("ninja")
    if not ninja:
        parser.error("ninja is required")

    sys.path.insert(0, str(upstream / "tools"))
    import build_game
    import romfs_index

    layout = build_game.read_layout(generated)
    modules = [name for name, _, _ in layout]
    expected = upstream / "tools" / "data" / "expected-v1.0.1.json"
    hashes = json.loads(expected.read_text(encoding="utf-8"))["exefs_sha256"]
    if not modules or any(name not in hashes for name in modules):
        parser.error("the generated layout contains unexpected modules")
    romfs = prepared / "romfs"
    layout_header = (generated / "layout.h").read_text(encoding="utf-8")
    size = re.search(r"^#define ROMFS_SIZE (0x[0-9a-f]+)ull$", layout_header, re.MULTILINE)
    if not size or int(size[1], 16) != (romfs / "romfs.bin").stat().st_size:
        parser.error("the lift's RomFS size differs from the prepared image")
    for name in modules:
        with (prepared / "exefs" / name).open("rb") as image:
            if hashlib.file_digest(image, "sha256").hexdigest() != hashes[name]:
                parser.error(f"{name} does not match upstream's Astral Chain 1.0.1 code")
    # Match upstream's installer: dumps with identical game code can have
    # different metadata. The runtime verifies the metadata and META settings.
    hashes["main.npdm"] = hashlib.sha256((prepared / "exefs" / "main.npdm").read_bytes()).hexdigest()
    out.mkdir(parents=True, exist_ok=True)
    romfs_index.write(romfs, out)
    title = Path("/data/homebrew/PPSA99430")
    paths = {"exefs": title / "data/exefs", "romfs": title / "data/romfs", "profile": title / "profile"}
    glue = out / "modules.c"
    build_game.write_if_changed(glue, build_game.module_glue(layout, modules, hashes, paths, "v101"))

    path = build_game.ninja_path
    arg_path = build_game.cmd_path
    sources = [(glue, out / "modules.o")]
    for mod in modules:
        for source in build_game.chunk_files(generated, mod):
            sources.append((source, out / mod / (source.stem + ".o")))

    archive = out / "libac_ps5_lifted.a"
    lines = [
        "ninja_required_version = 1.10",
        f"cc = {arg_path(args.cc.absolute())}",
        f"ar = {arg_path(args.ar.absolute())}",
        "flags = -std=gnu11 -DAC_TARGET_PS5=1 -O1 -march=znver2 -fPIC -fvisibility=hidden "
        "-fno-strict-aliasing -Wno-return-type -Wno-unused-label "
        f"-I {arg_path(upstream / 'runtime')} -I {arg_path(generated)}",
        "rule compile",
        "  command = $cc $flags -MD -MF $out.d -c $in -o $out",
        "  deps = gcc",
        "  depfile = $out.d",
        "  description = CC $in",
        "rule archive",
        "  command = rm -f $tmp && $ar rcs $tmp @$out.rsp && mv $tmp $out",
        "  rspfile = $out.rsp",
        "  rspfile_content = $in_newline",
        "  description = AR $out",
    ]
    lines.extend(f"build {path(obj)}: compile {path(source)}" for source, obj in sources)
    lines.append(f"build {path(archive)}: archive " + " ".join(path(obj) for _, obj in sources))
    lines.append(f"  tmp = {arg_path(archive.with_suffix('.a.tmp'))}")
    lines.append(f"default {path(archive)}")
    plan = out / "build.ninja"
    build_game.write_if_changed(plan, "\n".join(lines) + "\n")
    subprocess.run([ninja, "-f", str(plan), "-j", str(args.jobs)], cwd=upstream, check=True)
    print(f"PS5 lifted archive: {archive}")


if __name__ == "__main__":
    main()
