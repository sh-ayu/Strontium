"""Check file-backed executable segments, including the secondary RX mapping."""
import mmap
import re
import struct
import sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
path = Path(sys.argv[1]) if len(sys.argv)>1 else root.parents[1]/"Research/android-1.26.71.1/libminecraftpe.so"
if not path.exists():
    print("SKIP: missing", path)
    sys.exit(0)
with path.open("rb") as f, mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ) as m:
    if m[:6]!=b"\x7fELF\x02\x01" or m[18:20]!=b"\xb7\0":
        raise ValueError("not AArch64 ELF")
    off, = struct.unpack_from("<Q",m,32)
    size,count=struct.unpack_from("<HH",m,54)
    segments=[]
    build=None
    for i in range(count):
        typ,flags,start,addr,_,length=struct.unpack_from("<IIQQQQ",m,off+i*size)
        if typ==1 and flags&1:
            segments.append((start,start+length,addr))
        if typ==4:
            pos=start
            while pos+12<=start+length:
                n,d,t=struct.unpack_from("<III",m,pos)
                pos+=12
                if t==3 and m[pos:pos+n]==b"GNU\0":
                    build=m[pos+4:pos+4+d].hex()
                pos+=((n+3)&~3)+((d+3)&~3)
    if build!="fe42af0577971740c92ff18cd32978ef4287d824":
        raise ValueError(build)
    print(build, len(segments), "RX mappings")
    for line in (root/"src/Targets.inc").read_text().splitlines():
        name,rva,kind,tail,pattern=re.fullmatch(r'TARGET\((\w+), (0x\w+), (\w+), (\d+), "([0-9a-f]{128})"\)',line).groups()
        hits=[]
        for start,end,addr in segments:
            at=start
            while (at:=m.find(bytes.fromhex(pattern[:96]),at,end))!=-1:
                if at+int(tail)+16<=end and m[at+int(tail):at+int(tail)+16]==bytes.fromhex(pattern[96:]):
                    hits.append(addr+at-start)
                at+=1
        print(name, list(map(hex,hits)))
        if hits!=[int(rva,16)]:
            raise ValueError(name)

