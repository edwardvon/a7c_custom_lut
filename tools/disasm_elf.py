#!/usr/bin/env python3
"""完整只读反汇编一个 ARM/Thumb ELF 共享库（跨固件版本可复用）。

函数边界来自 .ARM.exidx（无 exidx 时回退到 .dynsym 的 STT_FUNC 地址），
.text/.init/.fini 默认按 Thumb-2、.plt 默认按 ARM 解码；无法构成指令的
尾部/对齐字节（字面量池、数据表、PLT 间跳字节）以 DATA 行逐字节列出，
保证全部可执行节 100% 字节覆盖。

输出（outdir）：
  <tag>.asm.gz        完整清单（确定性输出，可用于版本间比对）
  <tag>.summary.json  节表/统计/函数索引/导出导入/输入 SHA-256

复用示例（跨固件版本）：
  python tools/disasm_elf.py <so 路径> <输出目录> --tag <版本标签>
  # 对比两版：导出符号 (name, value, size) 与 summary.json 的 functions 可直接 diff
"""
import argparse
import gzip
import hashlib
import json
import struct
import sys
import time
from collections import Counter
from pathlib import Path

from capstone import Cs, CS_ARCH_ARM, CS_MODE_ARM, CS_MODE_THUMB
from elftools.elf.elffile import ELFFile

BRANCH_MNEMONICS = {
    'bl', 'blx', 'b', 'b.w', 'beq', 'bne', 'bgt', 'bge', 'blt',
    'ble', 'bhi', 'bls', 'bcs', 'bcc', 'bmi', 'bpl', 'bvs', 'bvc',
}


def prel31(v):
    """EHABI PREL31：31 位有符号偏移（符号位为 bit30，bit31 忽略）。"""
    v &= 0x7FFFFFFF
    if v & 0x40000000:
        v -= 0x80000000
    return v


def section_sizes(elf):
    out = {}
    for s in elf.iter_sections():
        out[s.name] = dict(addr=s['sh_addr'], off=s['sh_offset'], size=s['sh_size'],
                           type=s['sh_type'], flags=s['sh_flags'])
    return out


def extract_exidx(data, secs):
    """返回 (函数起始地址列表, 跳过的 CANTUNWIND 项数)。"""
    if '.ARM.exidx' not in secs:
        return [], 0
    s = secs['.ARM.exidx']
    eaddr, eoff, esize = s['addr'], s['off'], s['size']
    starts = set()
    skipped = 0
    for k in range(0, esize, 8):
        w0, w1 = struct.unpack_from('<II', data, eoff + k)
        if w0 == 1:  # EXIDX_CANTUNWIND
            skipped += 1
            continue
        fn = (eaddr + k + prel31(w0)) & 0xFFFFFFFF
        starts.add(fn & ~1)
    return sorted(starts), skipped


def load_dynsym(elf):
    syms = []
    sec = elf.get_section_by_name('.dynsym')
    if sec:
        for s in sec.iter_symbols():
            if not s.name:
                continue
            syms.append(dict(
                name=s.name,
                value=s['st_value'],
                size=s['st_size'],
                shndx=s['st_shndx'],
                type=s['st_info']['type'],
                bind=s['st_info']['bind'],
                vis=s['st_other']['visibility'],
            ))
    return syms


def collect_starts(data, secs, syms, text_start, text_end):
    starts, skipped = extract_exidx(data, secs)
    starts = sorted({x for x in starts if text_start <= x < text_end})
    if not starts:
        # 回退：无 .ARM.exidx 时用导出/本地 STT_FUNC 地址作为边界
        starts = sorted({(s['value'] & ~1) for s in syms
                         if s['type'] == 'STT_FUNC' and s['value']
                         and text_start <= (s['value'] & ~1) < text_end})
    if text_start < (starts[0] if starts else text_end):
        starts.insert(0, text_start)
    return starts, skipped


def collect_ext_start_sources(elf, data, starts, text_start, text_end, md_text):
    """恢复 exidx 未单列的本地函数起点（跨版本库常出现叶函数/小 stub 缺失 exidx）。

    来源：1) .rel.dyn 中指向 .text 的 R_ARM_RELATIVE 代码指针（vtable/函数表）；
          2) 已解区间内直接 bl/blx 调用目标；
          3) 残留区间里的 Thumb 函数序言（push {..., lr}）经解码验证。
    返回 ({addr: source}, stats)。
    """
    sources = {}
    seg_rows = []
    for seg in elf.iter_segments():
        if seg['p_type'] == 'PT_LOAD' and seg['p_filesz']:
            seg_rows.append((seg['p_vaddr'], seg['p_vaddr'] + seg['p_filesz'],
                             seg['p_offset']))

    def va2off(va):
        for lo, hi, off in seg_rows:
            if lo <= va < hi:
                return off + (va - lo)
        return None

    def add(a, src):
        a &= ~1
        if text_start <= a < text_end and a not in starts:
            starts.add(a)
            sources.setdefault(a, src)

    # 1) 重定位代码指针
    relsec = elf.get_section_by_name('.rel.dyn')
    if relsec:
        for r in relsec.iter_relocations():
            if r['r_info_type'] != 23:  # R_ARM_RELATIVE
                continue
            o = va2off(r['r_offset'])
            if o is None or o + 4 > len(data):
                continue
            add(struct.unpack_from('<I', data, o)[0], 'reloc')

    # 2) 已按现有边界解码到的直接调用目标
    s_sorted = sorted(starts)
    call_targets = set()
    for i, st in enumerate(s_sorted):
        en = s_sorted[i + 1] if i + 1 < len(s_sorted) else text_end
        for ins in md_text.disasm(data[st:en], st):
            if ins.mnemonic in ('bl', 'blx') and ins.op_str.startswith('#0x'):
                try:
                    t = int(ins.op_str[1:], 16) & ~1
                except ValueError:
                    continue
                if text_start <= t < text_end and t not in starts:
                    call_targets.add(t)
    for t in sorted(call_targets):
        add(t, 'call')

    # 3) 序言扫描（只在已知起点之间的未单列字节中查找并验证）
    s_sorted = sorted(starts)
    cand = set()
    for i, st in enumerate(s_sorted):
        en = s_sorted[i + 1] if i + 1 < len(s_sorted) else text_end
        if en - st < 16:
            continue
        for a in range(st + 2, en, 2):
            h = struct.unpack_from('<H', data, a)[0]
            if (h & 0xFF00) == 0xB500 or h == 0xE92D:
                cand.add(a)
    for c in sorted(cand):
        ok = False
        for ins in md_text.disasm(data[c:c + 1200], c):
            m, op = ins.mnemonic, ins.op_str
            if (m in ('pop', 'pop.w') and 'pc' in op) or (m == 'bx' and op == 'lr') \
                    or m in ('b', 'b.w') or (m == 'ldr' and op.startswith('pc,')):
                ok = True
                break
            if ins.address + ins.size - c > 1000:
                break
        if ok:
            add(c, 'prologue')

    stats = Counter(sources.values())
    return sources, dict(stats)


def main():
    ap = argparse.ArgumentParser(description='完整只读反汇编 ARM/Thumb ELF SO')
    ap.add_argument('input', type=Path)
    ap.add_argument('outdir', type=Path)
    ap.add_argument('--tag', default=None, help='输出文件名前缀（默认取输入文件名主干）')
    ap.add_argument('--text-mode', choices=('thumb', 'arm'), default='thumb',
                    help='.text/.init/.fini 指令集（默认 thumb）')
    ap.add_argument('--plt-mode', choices=('arm', 'thumb'), default='arm',
                    help='.plt 指令集（默认 arm）')
    ap.add_argument('--recover-functions', action='store_true',
                    help='恢复 exidx 未单列的本地函数起点（reloc 指针/直接调用/序言扫描）')
    args = ap.parse_args()

    path = args.input
    outdir = args.outdir
    tag = args.tag or path.stem
    outdir.mkdir(parents=True, exist_ok=True)
    data = path.read_bytes()
    sha256 = hashlib.sha256(data).hexdigest()

    f = open(path, 'rb')
    elf = ELFFile(f)
    if elf.header.e_machine != 'EM_ARM':
        sys.exit(f'unsupported ELF machine: {elf.header.e_machine}')
    secs = section_sizes(elf)
    syms = load_dynsym(elf)

    defined = [s for s in syms if s['shndx'] not in ('SHN_UNDEF', 0)]
    imports = [s for s in syms if s['shndx'] in ('SHN_UNDEF', 0)]
    addr2name = {}
    for s in defined:
        va = s['value'] & ~1
        if va and va not in addr2name:
            addr2name[va] = s['name']

    if '.text' not in secs:
        sys.exit('ELF has no .text section')
    text = secs['.text']
    text_start, text_end = text['addr'], text['addr'] + text['size']
    starts, exidx_skipped = collect_starts(data, secs, syms, text_start, text_end)

    cap_text = CS_MODE_THUMB if args.text_mode == 'thumb' else CS_MODE_ARM
    md_text = Cs(CS_ARCH_ARM, cap_text)
    md_plt = Cs(CS_ARCH_ARM, CS_MODE_ARM if args.plt_mode == 'arm' else CS_MODE_THUMB)
    md_text.detail = False
    md_plt.detail = False

    recover_sources = {}
    recover_stats = {}
    if args.recover_functions:
        start_set = set(starts)
        recover_sources, recover_stats = collect_ext_start_sources(
            elf, data, start_set, text_start, text_end, md_text)
        starts = sorted(start_set)

    funcs = []
    for i, st in enumerate(starts):
        en = starts[i + 1] if i + 1 < len(starts) else text_end
        if en > st:
            funcs.append((st, en))

    stats = Counter()
    mnemonics = Counter()
    branch_kinds = Counter()
    funcs_index = []
    t0 = time.time()

    gz_path = outdir / f'{tag}.asm.gz'
    with gzip.open(gz_path, 'wt', encoding='utf-8', compresslevel=6) as out:
        out.write(f'; full disassembly {tag}\n')
        out.write(f'; source={path} bytes={len(data)} sha256={sha256}\n')
        out.write(f'; text=[{text_start:08x},{text_end:08x}) exidx_funcs={len(funcs)} '
                  f'skipped_exidx={exidx_skipped}\n')
        if args.recover_functions:
            out.write(f'; recovered_starts={json.dumps(recover_stats, sort_keys=True)}\n')
        out.write(f'; mode: .init/.text/.fini = {args.text_mode}; '
                  f'.plt = {args.plt_mode}; boundaries from .ARM.exidx (fallback .dynsym)\n\n')

        for sn in ('.init', '.fini'):
            if sn not in secs:
                continue
            s = secs[sn]
            seg = data[s['off']:s['off'] + s['size']]
            out.write(f'SECTION {sn} {s["addr"]:08x}-{s["addr"] + s["size"]:08x}\n')
            consumed = 0
            for ins in md_text.disasm(seg, s['addr']):
                consumed = (ins.address - s['addr']) + ins.size
                out.write(f'{ins.address:08x}: {ins.bytes.hex():<10s} '
                          f'{ins.mnemonic:<8s} {ins.op_str}\n')
                stats['extra_insns'] += 1
            if consumed < len(seg):
                p = s['addr'] + consumed
                while p < s['addr'] + len(seg):
                    chunk = data[s['off'] + (p - s['addr']):
                                 s['off'] + min(p - s['addr'] + 16, len(seg))]
                    out.write(f'{p:08x}: DATA {chunk.hex()}\n')
                    stats['extra_data_bytes'] += len(chunk)
                    p += 16
            out.write('\n')

        for idx, (st, en) in enumerate(funcs):
            nm = addr2name.get(st, f'sub_{st:08x}')
            named = st in addr2name
            stats['functions'] += 1
            if named:
                stats['functions_named'] += 1
            out.write(f'FUNC {idx:05d} {st:08x}-{en:08x} size={en - st} {nm}\n')
            ins_count = 0
            first_addr = None
            last_addr = None
            consumed = 0
            for ins in md_text.disasm(data[st:en], st):
                ins_count += 1
                mnem = ins.mnemonic
                mnemonics[mnem] += 1
                consumed = (ins.address - st) + ins.size
                if first_addr is None:
                    first_addr = ins.address
                last_addr = ins.address
                note = ''
                if mnem in BRANCH_MNEMONICS:
                    op = ins.op_str.strip()
                    if op.startswith('#0x'):
                        try:
                            tgt = int(op[1:], 16) & ~1
                            if mnem in ('bl', 'blx'):
                                branch_kinds['call'] += 1
                                stats['calls'] += 1
                            else:
                                branch_kinds['branch'] += 1
                            tname = addr2name.get(tgt)
                            if tname:
                                note = f' ; {tname}'
                        except ValueError:
                            pass
                out.write(f'{ins.address:08x}: {ins.bytes.hex():<10s} {mnem:<8s} '
                          f'{ins.op_str}{note}\n')
            stats['insns'] += ins_count
            stats['text_bytes_consumed'] += consumed
            if consumed < en - st:
                tail_start = st + consumed
                tail_len = en - tail_start
                stats['bytes_not_decoded'] += tail_len
                stats['funcs_with_undecoded_tail'] += 1
                # 未构成指令的尾部（内联字面量池/嵌入数据）逐字节列出，保证 100% 覆盖。
                p = tail_start
                while p < en:
                    chunk = data[p:min(p + 16, en)]
                    out.write(f'{p:08x}: DATA ' + chunk.hex() + '\n')
                    p += 16
                stats['data_lines'] += (tail_len + 15) // 16
            out.write('\n')
            funcs_index.append(dict(
                index=idx, start=st, end=en, size=en - st, name=nm,
                named=named, insns=ins_count, first=first_addr, last=last_addr,
                decoded=consumed,
            ))

        if '.plt' in secs:
            s = secs['.plt']
            out.write(f'SECTION .plt {s["addr"]:08x}-{s["addr"] + s["size"]:08x}\n')
            d = data[s['off']:s['off'] + s['size']]
            stats['plt_bytes'] = len(d)
            md_plt.skipdata = True
            for ins in md_plt.disasm(d, s['addr']):
                if ins.mnemonic == '.byte':
                    stats['plt_data_bytes'] += ins.size
                    out.write(f'{ins.address:08x}: DATA {ins.bytes.hex()}\n')
                else:
                    out.write(f'{ins.address:08x}: {ins.bytes.hex():<10s} '
                              f'{ins.mnemonic:<8s} {ins.op_str}\n')
                    stats['plt_insns'] += 1
            md_plt.skipdata = False
            out.write('\n')

    # 覆盖校验：已解码指令 + DATA 必须等于 .text 大小
    total_text = text_end - text_start
    if stats['text_bytes_consumed'] + stats['bytes_not_decoded'] != total_text:
        sys.exit(f'coverage mismatch: decoded={stats["text_bytes_consumed"]} '
                 f'data={stats["bytes_not_decoded"]} text={total_text}')
    stats['text_bytes'] = total_text
    stats['exidx_skipped'] = exidx_skipped
    if args.recover_functions:
        stats['recovered_total'] = len(recover_sources)
        for k, v in recover_stats.items():
            stats['recovered_' + k] = v
    stats['dynsym_total'] = len(syms)
    stats['dynsym_defined'] = len(defined)
    stats['dynsym_imports'] = len(imports)
    stats['dynsym_func_defined'] = sum(1 for s in defined if s['type'] == 'STT_FUNC'
                                       and s['shndx'] != 'SHN_ABS')
    stats['dynsym_object_defined'] = sum(1 for s in defined if s['type'] == 'STT_OBJECT')
    stats['dynsym_weak'] = sum(1 for s in syms if s['bind'] == 'STB_WEAK')

    # summary 保持确定性（不含耗时），便于跨版本直接比对
    summary = dict(
        tag=tag, path=str(path), file_bytes=len(data), sha256=sha256,
        entry=elf.header.e_entry, e_type=elf.header.e_type,
        sections={k: v for k, v in secs.items() if k in (
            '.init', '.plt', '.text', '.fini', '.rodata', '.ARM.exidx', '.ARM.extab',
            '.dynsym', '.dynstr', '.rel.dyn', '.rel.plt', '.data.rel.ro', '.data', '.bss')},
        stats=dict(stats), exidx_first=starts[0] if starts else 0,
        exidx_last=starts[-1] if starts else 0,
        top_mnemonics=mnemonics.most_common(40),
        branch_kinds=dict(branch_kinds),
        functions=funcs_index,
        exports=[s for s in defined if s['value']],
        imports=sorted({s['name'] for s in imports}),
    )
    with open(outdir / f'{tag}.summary.json', 'w', encoding='utf-8') as jf:
        json.dump(summary, jf, ensure_ascii=False, indent=1)

    elapsed = round(time.time() - t0, 1)
    print(json.dumps(dict(tag=tag, sha256=sha256, gz_bytes=gz_path.stat().st_size,
                          elapsed_s=elapsed, stats=dict(stats),
                          top_mnemonics=mnemonics.most_common(12)),
                     ensure_ascii=False))


if __name__ == '__main__':
    main()
