"""Read one Strontium diagnosis file or a logcat capture of one diagnosis."""
import re
import sys
from pathlib import Path


def report(text):
    rows = [dict(re.findall(r"(\w+)=(\w+)", line)) for line in re.findall(r"\bgd (.*)", text)]
    headers = [r for r in rows if "overflow" in r]
    if len(headers) != 1:
        raise ValueError("Expected exactly one gd summary")
    header = headers[0]
    totals = [r for r in rows if "total" in r]
    details = [r for r in rows if "draws" in r]
    frames = sum(len(line.split()) for line in re.findall(r"\bgf (.*)", text))
    draws = sum(int(r["total"]) for r in totals)
    if not frames or not draws or draws != sum(int(r["draws"]) for r in details) + int(header["overflow"]):
        raise ValueError("Missing frames, no draws, or incomplete gd rows")
    expected = re.findall(r"glStall frames=(\d+)", text)
    if expected and int(expected[-1]) != frames:
        raise ValueError("Incomplete gf rows")
    print(f"{frames} frames, {draws / frames:.2f} observed draws/frame", header)
    uniform = re.findall(r"\bgu (.*)", text)
    if len(uniform) > 1:
        raise ValueError("Multiple uniform diagnoses")
    if uniform:
        fields = dict(re.findall(r"(\w+)=([0-9/]+)", uniform[0]))
        print("same range: equal", fields["sameRangeEqual"], "unknown", fields["sameRangeUnknown"])
        if "replay" in fields:
            replay, consecutive, size = (int(fields[k]) for k in ("replay", "consecutive", "candidateBytes"))
            if not 0 <= consecutive <= replay or not 4 * consecutive <= size <= 64 * consecutive:
                raise ValueError("Inconsistent replay counters")
            print("decoder uploads/frame", replay / frames, "consecutive matches/frame", consecutive / frames,
                  "matching bytes/frame", size / frames)
        for name in ("mat4", "mat3", "vec4", "int", "intv"):
            calls, compared, equal = map(int, fields[name].split("/"))
            if not 0 <= equal <= compared <= calls:
                raise ValueError("Inconsistent uniform counters")
            print(name, "equal/comparable/all", equal, compared, calls,
                  f"{100*equal/calls:.2f}% of all" if calls else "n/a")
    for row in totals:
        print(row["api"], row["total"])
    for row in sorted(details, key=lambda r: -int(r["draws"]))[:20]:
        print(row)


if __name__ == "__main__":
    report(Path(sys.argv[1]).read_text(encoding="utf-8-sig", errors="replace"))
