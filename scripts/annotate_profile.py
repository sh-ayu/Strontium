"""Adds function names to a /stro sample report using the map written by /stro symbols.

Usage: python -I scripts/annotate_profile.py <map.txt> <profile.txt> [more profiles...]
Lines like "Minecraft.Windows.exe+0x1234" become "Minecraft.Windows.exe+0x1234  Class::function".
Only exact function-start matches are named, so a name is never attached to the wrong function.
Writes <profile>.named.txt next to each input.
"""

import re
import subprocess
import sys


def load_map(path):
    names = {}
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            rva, _, symbol = line.rstrip("\r\n").partition(" ")
            if symbol:
                names.setdefault(int(rva, 16), symbol)
    return names


def demangle_all(symbols):
    # llvm-undname reads one name per line from stdin.
    try:
        out = subprocess.run(["llvm-undname"], input="\n".join(symbols), capture_output=True, text=True, check=False).stdout
    except FileNotFoundError:
        return {s: s for s in symbols}
    readable = {}
    current = None
    for line in out.splitlines():
        if line in symbols and current is None:
            current = line
        elif current is not None:
            readable[current] = line.strip()
            current = None
    return {s: readable.get(s, s) for s in symbols}


def main():
    names = load_map(sys.argv[1])
    pattern = re.compile(r"Minecraft\.Windows\.exe\+0x([0-9a-f]+)")
    for profile in sys.argv[2:]:
        text = open(profile, encoding="utf-8", errors="replace").read()
        used = sorted({names[int(m.group(1), 16)] for m in pattern.finditer(text) if int(m.group(1), 16) in names})
        readable = demangle_all(used)

        def replace(m):
            rva = int(m.group(1), 16)
            symbol = names.get(rva)
            return m.group(0) + ("  " + readable[symbol] if symbol else "")

        named = pattern.sub(replace, text)
        out = profile.rsplit(".", 1)[0] + ".named.txt"
        open(out, "w", encoding="utf-8").write(named)
        total = len(set(pattern.findall(text)))
        print(f"{out}: named {len(used)} of {total} game functions")


if __name__ == "__main__":
    main()
