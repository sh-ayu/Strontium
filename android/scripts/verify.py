"""Checks Strontium.mcmod: manifest, an ARM64 ELF with 16 KiB pages, and the needed libraries."""
import json
import struct
import sys
from pathlib import Path
from zipfile import ZipFile

ALLOWED = {"libc++_shared.so", "liblog.so", "libdl.so", "libc.so", "libm.so", "libpreloader.so"}

path = sys.argv[1]
with ZipFile(path) as archive:
    names = set(archive.namelist())
    assert len(names) == len(archive.namelist()) and archive.testzip() is None
    manifest = json.loads(archive.read("manifest.json"))
    assert manifest["version"] == "1.1.0" and manifest["name"] == "Strontium"
    assert manifest["entry"] == "libStrontium.so" and manifest["icon"] == "icon.png"
    assert archive.read("icon.png").startswith(b"\x89PNG\r\n\x1a\n")
    assert b"libc++" in archive.read("NOTICE.toolchain")
    assert manifest["type"] == "preload-native", manifest
    assert manifest["minecraft_versions"] == ["1.26.71.1"], manifest
    assert {"manifest.json", manifest["entry"], manifest["icon"], "LICENSE", "THIRD_PARTY_NOTICES.md", "NOTICE.toolchain"} == names, names
    elf = archive.read(manifest["entry"])

assert b"PLGetModRegistration\0" in elf
assert b"preloaderLogger" not in elf and b"_ZN2pl3log" not in elf
assert elf[:6] == b"\x7fELF\x02\x01", "not ELF64 little-endian"
e_type, e_machine = struct.unpack_from("<HH", elf, 16)
assert e_type == 3 and e_machine == 0xB7, (e_type, e_machine)
e_phoff, e_shoff = struct.unpack_from("<QQ", elf, 32)
e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHHHH", elf, 54)

loads, dynamic = [], None
for i in range(e_phnum):
    p_type, p_flags, p_offset, p_vaddr, _, p_filesz, _, p_align = struct.unpack_from("<IIQQQQQQ", elf, e_phoff + i * e_phentsize)
    if p_type == 1:
        loads.append((p_offset, p_vaddr, p_align))
    elif p_type == 2:
        dynamic = (p_offset, p_filesz)
# Android 15+ 16 KiB page devices need every PT_LOAD aligned to at least 16 KiB.
assert loads and all(align >= 0x4000 and vaddr % align == offset % align for offset, vaddr, align in loads), loads

sections = [struct.unpack_from("<IIQQQQIIQQ", elf, e_shoff + i * e_shentsize) for i in range(e_shnum)]
# Resolve DT_STRTAB through the dynamic segment.
tags = {}
needed = []
offset, size = dynamic
for i in range(0, size, 16):
    tag, value = struct.unpack_from("<qQ", elf, offset + i)
    if tag == 0:
        break
    if tag == 1:
        needed.append(value)
    tags.setdefault(tag, value)
strtab_vaddr = tags[5]
strtab_offset = next(s[4] + (strtab_vaddr - s[3]) for s in sections if s[3] <= strtab_vaddr < s[3] + s[5] and s[1] != 8)


def string(at):
    end = elf.index(b"\0", strtab_offset + at)
    return elf[strtab_offset + at:end].decode()


needed = [string(v) for v in needed]
assert set(needed) <= ALLOWED, needed
print(f"{path}: ARM64 shared object, {len(loads)} PT_LOAD aligned to 16 KiB, NEEDED={needed}")
print(f"manifest: {manifest['name']} {manifest['version']} for {manifest['minecraft_versions']}")

# Only a defined, externally visible dynamic symbol is a usable entry point.
exports = set()
for section in sections:
    if section[1] != 11:
        continue
    strings = sections[section[6]][4]
    for at in range(section[4], section[4] + section[5], section[9]):
        name, info, other, index = struct.unpack_from("<IBBH", elf, at)
        if index and info >> 4 in (1, 2) and info & 15 == 2 and other & 3 == 0:
            exports.add(elf[strings + name:elf.index(b"\0", strings + name)])
assert b"PLGetModRegistration" in exports
print("PLGetModRegistration: exported")

# DT_FLAGS_1 / DF_1_NODELETE: retained detours must remain callable after disable.
assert tags.get(0x6ffffffb, 0) & 0x8, "missing DF_1_NODELETE"
print("DF_1_NODELETE: set")
