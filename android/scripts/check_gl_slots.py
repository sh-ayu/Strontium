"""Check src/GlSlots.inc and the submit slot against the game binary. Needs pyelftools and capstone."""
import re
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


def data(at, size):
    for s in loads:
        if s["p_vaddr"] <= at < s["p_vaddr"] + s["p_filesz"]:
            elf.stream.seek(s["p_offset"] + at - s["p_vaddr"])
            return elf.stream.read(size)
    return b""


found = {}
table = elf.get_section_by_name(".rela.plt")
symbols = elf.get_section(table["sh_link"])
for r in table.iter_relocations():
    assert r["r_info_type"] == 1026
    found[r["r_offset"]] = {symbols.get_symbol(r["r_info_sym"]).name}
# The initializer calls eglGetProcAddress(name), sometimes with a fallback, then stores x0.
pages, texts = {}, set()
for i in Cs(CS_ARCH_ARM64, CS_MODE_ARM).disasm(data(0x135FA680, 0xF90), 0x135FA680):
    a = i.op_str.replace("[", "").replace("]", "").split(", ")
    if i.mnemonic == "adrp":
        pages[a[0]] = int(a[1][1:], 16)
    elif i.mnemonic == "add" and len(a) == 3 and a[1] in pages and a[2][0] == "#":
        text = data(pages[a[1]] + int(a[2][1:], 16), 64).split(b"\0")[0]
        if text.startswith(b"gl"):
            texts.add(text.decode())
    elif i.mnemonic == "str" and a[0] == "x0" and a[1] == "x20" and len(a) == 3:
        found[0x14415000 + int(a[2][1:], 16)] = texts
        texts = set()

count = 0
for name, rva, source in re.findall(r"^GL_SLOT\((\w+), (0x\w+), (\w+),", (root / "src/GlSlots.inc").read_text(), re.M):
    names = found.get(int(rva, 16), set())
    if name not in names:
        raise SystemExit(f"{name} {rva} {source}: {names}")
    count += 1
submit = [r["r_addend"] for r in elf.get_section_by_name(".rela.dyn").iter_relocations() if r["r_offset"] == 0x14026DA8]
assert submit == [0x135F1668], submit
print(count, "GL slots and submit match")

# Resolve each decoder BL through its PLT stub to the named import.
source = (root / "src/UniformTrace.hpp").read_text()
pcs = re.search(r"uint32_t sites\[\]\{([^}]+)", source)[1].split(",")
api = ["glUniformMatrix4fv", "glUniformMatrix3fv", "glUniform4fv", None, "glUniform1iv"]
assert len(pcs) == len(api)
cs = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
for raw, label in zip(pcs, api):
    pc = int(raw, 0)
    if label is None:
        assert pc == 0
        continue
    branch, = cs.disasm(data(pc - 4, 4), pc - 4)
    assert branch.mnemonic == "bl"
    stub = int(branch.op_str[1:], 16)
    page, load = cs.disasm(data(stub, 8), stub)
    assert page.mnemonic == "adrp" and load.mnemonic == "ldr"
    slot = int(page.op_str.split("#")[1], 16) + int(load.op_str.split("#")[1][:-1], 16)
    assert found[slot] == {label}, (pc, label, found[slot])
print("4 uniform replay sites match")
# The A/B render size check replaces this entry in src/GlStallProbe.cpp.
slot, = re.findall(r'viewportSlot\{"glViewport", (0x\w+), true', (root / "src/GlStallProbe.cpp").read_text(encoding="utf-8"))
assert found[int(slot, 16)] == {"glViewport"}, slot
print("glViewport slot matches")

# RenderScale.cpp: import slots, and the two words that lead to the game window.
source = (root / "src/RenderScale.cpp").read_text(encoding="utf-8")
slots = [int(v, 16) for v in re.findall(r"\{(0x14\w+), reinterpret_cast", source)]
assert [found.get(s) for s in slots] == [{"glViewport"}, {"glScissor"}, {"ANativeWindow_getWidth"}, {"ANativeWindow_getHeight"}, {"ANativeWindow_setBuffersGeometry"}, {"glBlitFramebufferANGLE"}], slots
present = [(i.mnemonic, i.op_str) for i in Cs(CS_ARCH_ARM64, CS_MODE_ARM).disasm(data(0x135FB968, 24), 0x135FB968)]
assert present[0] == ("ldr", "x8, [x0, #0x30]") and present[2] == ("adrp", "x20, #0x143f0000"), present
assert present[3] == ("ldr", "x9, [x20, #0x708]") and present[4] == ("cmp", "x9, x8"), present
assert "base + 0x143f0708" in source and "+ 0x30)" in source
msaa = [(i.mnemonic, i.op_str) for i in Cs(CS_ARCH_ARM64, CS_MODE_ARM).disasm(data(0x135F2760, 28), 0x135F2760)]
assert msaa[:5] == [("adrp", "x8, #0x14415000"), ("mov", "w9, #0x6b38"), ("ldr", "x8, [x8, #0x898]"),
                    ("movk", "w9, #0x1d, lsl #16"), ("ldr", "w1, [x8, x9]")], msaa
print("render scale slots and window match")

# Hooks.cpp: the two GL_GPU_DISJOINT_EXT questions inside the timer collector, and the slot they use.
assert found[0x14096600] == {"glGetIntegerv"}
for lr in (0x135F9938, 0x135F9970):
    code = [(i.mnemonic, i.op_str) for i in Cs(CS_ARCH_ARM64, CS_MODE_ARM).disasm(data(lr - 0x50, 0x50), lr - 0x50)]
    assert code[-1] == ("bl", "#0x137da990") and ("mov", "w0, #0x8fbb") in code, code[-3:]
# The answer is only read here: zero means that the measurement is kept.
tail = [(i.mnemonic, i.op_str) for i in Cs(CS_ARCH_ARM64, CS_MODE_ARM).disasm(data(0x135F9970, 8), 0x135F9970)]
assert tail == [("ldr", "w8, [sp]"), ("cbz", "w8, #0x135f99bc")], tail
print("gpu sync questions match")
