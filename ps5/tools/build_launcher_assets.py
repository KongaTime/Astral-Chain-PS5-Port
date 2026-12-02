"""Build the launcher background and copy its font into a title folder."""
import argparse
from pathlib import Path
import shutil
import struct
import hashlib

from PIL import Image

parser = argparse.ArgumentParser()
parser.add_argument("--out", type=Path, required=True)
parser.add_argument("--romfs-index", type=Path)
args = parser.parse_args()
root = Path(__file__).resolve().parents[2]
args.out.mkdir(parents=True, exist_ok=True)
image = Image.open(root / "ps5/assets/launcher-background.png").convert("RGBA")
with (args.out / "launcher-background.bgra").open("wb") as output:
    output.write(struct.pack("<III", 0x47424341, image.width, image.height))
    output.write(image.tobytes("raw", "BGRA"))
shutil.copyfile(root / "upstream/runtime/ui/fonts/Roboto-Medium.ttf",
                args.out / "launcher-font.ttf")
licenses = args.out.parent / "licenses"
licenses.mkdir(exist_ok=True)
for source, name in [
    (root / "upstream/runtime/ui/fonts/LICENSE-Roboto.txt", "LICENSE-Roboto.txt"),
    (root / "licenses/totk-ps5-recomp.txt", "totk-ps5-recomp.txt"),
    (root / "ps5/vendor/hactool/LICENSE", "hactool-MIT.txt"),
    (root / "ps5/vendor/hactool/mbedtls/LICENSE", "mbedtls-LICENSE.txt"),
    (root / "ps5/vendor/hactool/mbedtls/apache-2.0.txt", "mbedtls-apache-2.0.txt"),
]:
    shutil.copyfile(source, licenses / name)
if args.romfs_index:
    data = args.romfs_index.read_bytes()
    if hashlib.sha256(data).hexdigest() != "19cc4675df259d0c2f4e3fbbebb0feac8817a8e8ee180c23bc58c131dfd86ca9":
        raise SystemExit("Launcher requires the verified Astral Chain 1.0.1 RomFS index")
    (args.out / "romfs-index.bin").write_bytes(data)
