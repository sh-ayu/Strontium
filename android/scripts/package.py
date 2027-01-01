"""Builds Strontium.mcmod for LeviLauncher next to the built library."""
import json
import sys
from pathlib import Path
from zipfile import ZipFile, ZipInfo, ZIP_DEFLATED

root = Path(__file__).resolve().parents[1]
lib = Path(sys.argv[1]).resolve()
ndk_notice = (Path(sys.argv[2]) / "NOTICE.toolchain").read_bytes()
icon = root.parent / "assets/icon.png"
manifest = dict(type="preload-native", name="Strontium", author="sh-ayu",
                description="Client-side performance mod with a built-in A/B benchmark.",
                version="1.0.2", minecraft_versions=["1.26.71.1"], entry=lib.name,
                icon="icon.png", overwrite_files=["icon.png"], overwrite_folders=[])

elf = lib.read_bytes()
if elf[:6] != b"\x7fELF\x02\x01" or elf[18:20] != b"\xb7\x00":
    raise ValueError("Expected little-endian ARM64 ELF")
entries = {"manifest.json": json.dumps(manifest, indent=2).encode(), lib.name: elf,
           "icon.png": icon.read_bytes(),
           "NOTICE.toolchain": ndk_notice,
           "LICENSE": (root.parent / "LICENSE").read_bytes(),
           "THIRD_PARTY_NOTICES.md": (root / "THIRD_PARTY_NOTICES.md").read_bytes()}
path = lib.parent / "Strontium.mcmod"
with ZipFile(path, "w", ZIP_DEFLATED) as archive:
    for key, data in entries.items():
        archive.writestr(ZipInfo(key, (2026, 12, 20, 0, 0, 0)), data, compress_type=ZIP_DEFLATED)
with ZipFile(path) as archive:
    if archive.testzip() or any(archive.read(k) != v for k, v in entries.items()):
        raise ValueError(path)
print(path)
