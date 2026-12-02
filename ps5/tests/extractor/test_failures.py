"""Check that failed preparation never replaces an installed file or leaks keys."""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

executable = sys.argv[1]

def check(files, expected):
    with tempfile.TemporaryDirectory(dir=Path(executable).resolve().parent) as folder:
        root = Path(folder)
        sentinel = root / "data/exefs/main"
        sentinel.parent.mkdir(parents=True)
        sentinel.write_bytes(b"installed-game-must-survive")
        for name, data in files.items():
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        run = subprocess.run([executable, folder], capture_output=True, text=True)
        assert run.returncode == 1, run
        assert expected in run.stderr, run.stderr
        assert "Invalid NCA header!" not in run.stderr, run.stderr
        assert "0123456789abcdef" not in run.stdout + run.stderr
        assert sentinel.read_bytes() == b"installed-game-must-survive"
        assert not (root / "data/.preparing").exists()
        assert not any(p.is_file() for p in (root / "data/.prepare").rglob("*"))

check({}, "MISSING input/prod.keys")
check({"input/prod.keys": b"header_key = invalid\n"}, "INVALID prod.keys")
keys = b"header_key = " + b"0123456789abcdef" * 4 + b"\n"
check({"input/prod.keys": keys}, "MISSING input/game.xci")
check({"input/prod.keys": keys, "input/game.xci": b"PFS0"}, "INVALID GAME PARTITION")
check({"input/prod.keys": keys, "input/game.xci": struct.pack("<4sIII", b"PFS0", 0xffffffff, 0, 0)}, "INVALID GAME PARTITION")
check({"input/exefs/main": b"wrong-release"}, "GAME HASH MISMATCH")
with tempfile.TemporaryDirectory() as folder:
    path = Path(folder) / "fixture.nsp"
    subprocess.run([executable, "--fixture", str(path), "correct"], check=True)
    container = path.read_bytes()
    fixture_keys = b"header_key = " + bytes(range(32)).hex().encode() + b"\n"
    check({"input/prod.keys": fixture_keys, "input/game.xci": container}, "MISSING input/update.nsp")
    check({"input/prod.keys": fixture_keys, "input/game.xci": container, "input/update.nsp": container},
          "COULD NOT READ UPDATED EXEFS AND ROMFS")
    subprocess.run([executable, "--fixture", str(path), "wrong"], check=True)
    check({"input/prod.keys": fixture_keys, "input/game.xci": path.read_bytes()}, "WRONG GAME VERSION")
print("9 preparation failure and container-selection cases passed")
