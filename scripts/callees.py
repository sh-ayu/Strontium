"""Lists the direct call targets of game functions, named with the /stro symbols map.

Usage: python -I scripts/callees.py <Minecraft.Windows.exe> <map.txt> <rva> [rva...]
Function bounds come from the exe's .pdata (via llvm-objdump --unwind-info is too slow, so the
.pdata table is read directly). Useful for naming internal (unexported) functions by what they call.
"""

import re
import shutil
import struct
import subprocess
import sys

IMAGE_BASE = 0x140000000


def load_map(path):
    names = {}
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            rva, _, symbol = line.rstrip("\r\n").partition(" ")
            if symbol:
                names.setdefault(int(rva, 16), symbol)
    return names


def pdata(exe):
    data = open(exe, "rb").read()
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    nsec = struct.unpack_from("<H", data, pe + 6)[0]
    opt = pe + 24
    exc_rva, exc_size = struct.unpack_from("<II", data, opt + 112 + 3 * 8)
    sec = opt + struct.unpack_from("<H", data, pe + 20)[0]
    for i in range(nsec):
        off = sec + i * 40
        va, rawsize, rawptr = struct.unpack_from("<I", data, off + 12)[0], *struct.unpack_from("<II", data, off + 16)
        vsize = struct.unpack_from("<I", data, off + 8)[0]
        if va <= exc_rva < va + max(vsize, rawsize):
            start = rawptr + exc_rva - va
            return [struct.unpack_from("<III", data, start + k * 12) for k in range(exc_size // 12)]
    return []


def demangle(symbols):
    tool = shutil.which("llvm-cxxfilt")
    if not tool or not symbols:
        return {}
    out = subprocess.run([tool], input="\n".join(symbols), capture_output=True, text=True).stdout.splitlines()
    return dict(zip(symbols, out)) if len(out) == len(symbols) else {}


def main():
    exe, map_path, rvas = sys.argv[1], sys.argv[2], [int(x, 16) for x in sys.argv[3:]]
    names = load_map(map_path)
    funcs = pdata(exe)
    bounds = {b: e for b, e, _ in funcs}
    for rva in rvas:
        end = bounds.get(rva)
        if end is None:
            print(f"== {rva:#x}: not a function start")
            continue
        asm = subprocess.run(
            ["llvm-objdump", "-d", "--no-show-raw-insn", f"--start-address={IMAGE_BASE + rva:#x}",
             f"--stop-address={IMAGE_BASE + end:#x}", exe],
            capture_output=True, text=True).stdout
        calls = []
        for m in re.finditer(r"call[q]?\s+(?:\*.*|0x([0-9a-f]+))", asm):
            if m.group(1):
                calls.append(int(m.group(1), 16) - IMAGE_BASE)
        indirect = len(re.findall(r"call[q]?\s+\*", asm))
        named = sorted({names[c] for c in calls if c in names})
        readable = demangle(named) if named else {}
        print(f"== {rva:#x} size {end - rva} bytes, {len(calls)} direct calls, {indirect} indirect")
        seen = set()
        for c in calls:
            if c in seen:
                continue
            seen.add(c)
            label = readable.get(names.get(c, ""), names.get(c, ""))
            print(f"   -> {c:#x} {label[:160]}")


if __name__ == "__main__":
    main()
