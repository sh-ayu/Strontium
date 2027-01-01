"""Check that the chunk queue uses the camera published by src/TerrainGate.hpp against the game binary."""
import sys
from pathlib import Path

from capstone import CS_ARCH_ARM64, CS_MODE_ARM, Cs
from elftools.elf.elffile import ELFFile

root = Path(__file__).resolve().parents[1]
path = Path(sys.argv[1]) if len(sys.argv) > 1 else root.parents[1] / "Research/android-1.26.71.1/libminecraftpe.so"
if not path.exists():
    print("SKIP: missing", path)
    sys.exit(0)
elf = ELFFile(path.open("rb"))
loads = [s for s in elf.iter_segments() if s["p_type"] == "PT_LOAD"]
md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)


def code(at, count):
    for s in loads:
        if s["p_vaddr"] <= at < s["p_vaddr"] + s["p_filesz"]:
            elf.stream.seek(s["p_offset"] + at - s["p_vaddr"])
            return [f"{i.mnemonic} {i.op_str}".strip() for i in md.disasm(elf.stream.read(count * 4), at)]
    return []


def expect(at, *lines):
    assert code(at, len(lines)) == list(lines), (hex(at), code(at, len(lines)))


expect(0xAD7EDD0, "ldr x8, [x0, #0x948]")  # the queue's camera ...
expect(0xAD8AE88, "ldr x19, [x27, #0x948]")  # ... is the type that has the eye position
expect(0xAD8B028, "add x26, x27, #0x61c")
writes = [l for l in code(0xAD8AE88, (0xAD8B028 - 0xAD8AE88) // 4) if l.split()[1:2] in (["x27,"], ["w27,"]) and
          not l.startswith(("str", "stp", "cmp", "cbz", "cbnz", "tbz", "tbnz"))]
assert not writes, writes
print("terrain camera matches")
