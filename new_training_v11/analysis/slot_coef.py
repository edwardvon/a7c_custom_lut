"""只读：按槽列出指定 v2 包的有效设备域 coef8（shear4/gain4）与贴边标记。"""
import pathlib
import struct
import sys

REF = [-32, -32, -32, -32, 128, 128, 128, 128]

for arg in sys.argv[1:]:
    p = pathlib.Path(arg)
    b = p.read_bytes()
    ver, cnt, esz = struct.unpack_from("<III", b, 8)
    print(f"== {p.name} ver={ver} slots={cnt}")
    for i in range(cnt):
        e = b[20 + i * esz:20 + (i + 1) * esz]
        lid = e[:32].split(b"\0")[0].decode()
        if ver == 1:
            c = list(struct.unpack_from("<8h", e, 132))
        else:
            base = list(struct.unpack_from("<8h", e, 2152))
            c = [x + y for x, y in zip(base, REF)]
        rail = (any(v <= -240 or v >= 248 for v in c[:4])
                or any(v <= 15 or v >= 248 for v in c[4:]))
        print(f"{i + 1:2d} {lid:22s} shear={c[:4]} gain={c[4:]} rail={rail}")
