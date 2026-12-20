"""只读核对：looks/ 下各包的有效设备域 coef8 范围与贴边/越界情况。"""
import pathlib
import struct

ROOT = pathlib.Path(r"e:\coding\sony\a7c_custom_lut")
REF = [-32, -32, -32, -32, 128, 128, 128, 128]
IDENT = [-42, -86, -42, -86, 64, 64, 64, 64]


def entries(path):
    b = path.read_bytes()
    ver, cnt, esz = struct.unpack_from("<III", b, 8)
    out = []
    for i in range(cnt):
        e = b[20 + i * esz:20 + (i + 1) * esz]
        if ver == 1:
            c = list(struct.unpack_from("<8h", e, 132))
        else:
            base = list(struct.unpack_from("<8h", e, 2152))
            c = [x + y for x, y in zip(base, REF)]
        out.append(c)
    return ver, out


print(f"{'bundle':46s} ver  shear[min,max]        gain[min,max]     rail_hits  max|C-I|")
for p in sorted((ROOT / "looks").glob("*.bin")):
    ver, cs = entries(p)
    sh = [c[k] for c in cs for k in range(4)]
    ga = [c[k] for c in cs for k in range(4, 8)]
    rails = sum(1 for v in sh if v <= -240 or v >= 248) + sum(1 for v in ga if v <= 15 or v >= 248)
    dev = max(abs(c[k] - IDENT[k]) for c in cs for k in range(8))
    print(f"{p.name:46s} {ver}    [{min(sh):4d},{max(sh):4d}]      [{min(ga):4d},{max(ga):4d}]      {rails:3d}        {dev:4d}")
