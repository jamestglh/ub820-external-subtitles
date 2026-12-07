"""The ten disc-controls patch sites (features/uop/bd_patches.json, dvd_patches.json) run on the REAL stock
code of firmware 1.82 and 1.85 under Unicorn: the program or library is mapped at its link address, each case
runs the firmware's own instructions from just before the site to the store or branch that consumes it, once
with the stock bytes and once with the manifest's "unlock" bytes, on inputs that set every mask bit.

    python source/tests/features/uop/uop_emulation_test.py
    (UB820_FIRMWARE_DIR = the 1.82 extract's appfs/dtvrec/bin, UB820_FIRMWARE_DIR_185 = the 1.85 one)

Stock must show the disc's mask (the proof the case reaches the site); unlock must show none, and what is not a
disc mask must stay: resume_intention, the HAVi and mouse fields, the DVD cell access restriction.
  S1 pl_mask    0xe357c the PlayList UO_mask_table words as stored for the getters
  S2 pi_mask    0xe4678 the PlayItem's
  S3 page_mask  0xb2efc the new page's mask stored to the PBUC context +0x70
  S4 mobj_masks 0xd8870 MovieObject flags byte: menu call, title search, resume
  S5 bdjo_masks 0xd4a44 TerminalInfo +5..+9
  D1/D2 vobu_gate, pgc_gate 0x2a37c670 (dvd_nv_uop_ctl_check), the whole function with its callees
  D3 ptt_uop    0x2a37cb5c the UOP1 branch;  D4 time_uop 0x2a37cdc4: the UOP0 branch and r1 at the call
  D5 report     DVD_Current_UOP_CTL, the whole function (its lock calls return at once)
Prints one line per case and a summary; exit 1 on any failure, 0 with "skipped" without firmware or Unicorn."""
import io, json, os, struct, sys
from pathlib import Path

ROOT = next(p for p in Path(__file__).resolve().parents if (p / 'build.py').is_file())
MANIFESTS = {'bd': ROOT / 'features/uop/bd_patches.json', 'dvd': ROOT / 'features/uop/dvd_patches.json'}
STACK, SCRATCH, RET = 0x7f000000, 0x60000000, 0x5f000000
# every output the code must write starts as this byte: a case that skips a store cannot look like zero
SENTINEL = 0xa5
# the PBUC context +0x70 the page mask goes to (1.82, 1.85: the data moved +0xf0)
PAGE_MASK_SLOTS = (0xaf5948 + 0x70, 0xaf5a38 + 0x70)


def firmware_dirs():
    out = {}
    for ver, env in (('1.82', 'UB820_FIRMWARE_DIR'), ('1.85', 'UB820_FIRMWARE_DIR_185')):
        if os.environ.get(env):
            out[ver] = Path(os.environ[env])
    return out


class Image:
    """An ELF's PT_LOAD segments at their virtual addresses, with the site bytes chosen."""
    def __init__(self, path, sites, choice):
        from elftools.elf.elffile import ELFFile
        from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_PROT_ALL
        from unicorn.arm_const import UC_ARM_REG_C1_C0_2, UC_ARM_REG_FPEXC
        data = path.read_bytes()
        elf = ELFFile(io.BytesIO(data))
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
        for s in elf.iter_segments():
            if s['p_type'] != 'PT_LOAD':
                continue
            lo = s['p_vaddr'] & ~0xfff
            hi = (s['p_vaddr'] + s['p_memsz'] + 0xfff) & ~0xfff
            self.uc.mem_map(lo, hi - lo, UC_PROT_ALL)
            self.uc.mem_write(s['p_vaddr'], data[s['p_offset']:s['p_offset'] + s['p_filesz']])
        for base, size in ((STACK - 0x10000, 0x20000), (SCRATCH, 0x10000), (RET, 0x1000)):
            self.uc.mem_map(base, size, UC_PROT_ALL)
        self.uc.mem_write(RET, b'\xfe\xe7' * 8)                      # b . : where a function returns to
        self.uc.reg_write(UC_ARM_REG_C1_C0_2, self.uc.reg_read(UC_ARM_REG_C1_C0_2) | (0xf << 20))
        self.uc.reg_write(UC_ARM_REG_FPEXC, 0x40000000)               # VFP/NEON on (S3 uses d16)
        for x in sites:
            want = bytes.fromhex(x['expected'])
            if bytes(self.uc.mem_read(x['addr'], len(want))) != want:
                raise SystemExit('%s: %s %#x is not stock' % (path, x['name'], x['addr']))
            self.uc.mem_write(x['addr'], bytes.fromhex(x['choices'][choice]))

    def reg(self, name, value=None):
        from unicorn import arm_const
        r = getattr(arm_const, 'UC_ARM_REG_' + name.upper())
        if value is None:
            return self.uc.reg_read(r)
        self.uc.reg_write(r, value)

    def w(self, addr, data):
        self.uc.mem_write(addr, data)

    def r(self, addr, n):
        return bytes(self.uc.mem_read(addr, n))

    def run(self, start, stops, limit=20000):
        """From start (Thumb) until pc is one of stops; returns that pc."""
        from unicorn import UC_HOOK_CODE
        hit = []

        def hook(uc, addr, size, user):
            if addr in stops:
                hit.append(addr)
                uc.emu_stop()
        h = self.uc.hook_add(UC_HOOK_CODE, hook)
        self.reg('sp', STACK)
        self.reg('lr', RET | 1)
        try:
            self.uc.emu_start(start | 1, RET + 0x100, count=limit)
        finally:
            self.uc.hook_del(h)
        return hit[0] if hit else None


def sites_of(manifest, ver):
    m = json.loads(manifest.read_text())
    addrs = {x['name']: x['target'] for x in m['sites']}
    for v in m.get('variants', []):
        if v['firmware'] == ver:
            addrs = v['sites']
    return m, [dict(x, addr=int(addrs[x['name']], 0)) for x in m['sites']]


def bd_cases(img):
    """apl_bdv: the five readers. Returns {case: observed} for the caller to compare."""
    out = {}
    pattern = bytes(range(1, 9))
    # S1: ldr r1,[r2]; ...; the getter's output (two words, each byte-swapped, swapped over)
    img.w(SCRATCH, pattern); img.w(SCRATCH + 0x100, bytes([SENTINEL]) * 8)
    img.reg('r2', SCRATCH); img.reg('r4', SCRATCH + 0x100)
    pc = img.run(0xe35ac, {0xe35c2})
    out['S1'] = (pc, img.r(SCRATCH + 0x100, 8).hex())
    # S2: the same for the PlayItem
    img.w(SCRATCH + 0x100, bytes([SENTINEL]) * 8)
    img.reg('r3', SCRATCH); img.reg('r5', SCRATCH + 0x100)
    pc = img.run(0xe46d6, {0xe46ec})
    out['S2'] = (pc, img.r(SCRATCH + 0x100, 8).hex())
    # S3: the page's mask at r6 (8-aligned) into the PBUC context +0x70 (r7 from the function's own movw/movt)
    img.w(SCRATCH + 0x200, pattern); img.w(SCRATCH + 0x300, b'\0' * 16)
    for slot in PAGE_MASK_SLOTS:
        img.w(slot, bytes([SENTINEL]) * 8)
    img.reg('r6', SCRATCH + 0x200); img.reg('r3', SCRATCH + 0x300); img.reg('lr', SCRATCH + 0x300)
    pc = img.run(0xb2f38, {0xb2f56})
    ctx = img.reg('r7')
    out['S3'] = (pc, img.r(ctx + 0x70, 8).hex())
    # S4: MovieObject flags 0xe000 (resume, menu call, title search) and 0x6000 (no resume), into a byte 0xa8
    for name, flags in (('S4', b'\xe0\x00'), ('S4n', b'\x60\x00')):
        img.w(SCRATCH + 0x400, flags + b'\0' * 6); img.w(SCRATCH + 0x500, struct.pack('<III', SCRATCH + 0x400, 0, 64))
        img.w(SCRATCH + 0x600, b'\0' * 0x20); img.w(SCRATCH + 0x700, b'\0\0\0\0\xa8\0\0\0')
        img.reg('r4', SCRATCH + 0x400); img.reg('r5', SCRATCH + 0x400); img.reg('r1', SCRATCH + 0x500)
        img.reg('r0', SCRATCH + 0x600); img.reg('r2', SCRATCH + 0x700); img.reg('r6', 64 - 3)
        pc = img.run(0xd88a4, {0xd88e4})
        out[name] = (pc, '%02x' % img.r(SCRATCH + 0x704, 1)[0])
    # S5: TerminalInfo flags byte 0x7f (HAVi 7, menu call, title search, mouse supported, mouse interest)
    img.w(SCRATCH + 0x800, b'\0' * 5 + b'\x7f' + b'\0' * 10); img.w(SCRATCH + 0x900, b'\0' * 16); img.w(SCRATCH + 0xa00, bytes([SENTINEL]) * 16)
    img.w(STACK + 0x20, struct.pack('<I', SCRATCH + 0xb00))
    img.reg('r5', SCRATCH + 0x800); img.reg('r1', SCRATCH + 0x900); img.reg('r2', SCRATCH + 0xa00); img.reg('r6', 0)
    pc = img.run(0xd4af2, {0xd4b1e})
    out['S5'] = (pc, img.r(SCRATCH + 0xa05, 5).hex())
    return out


def navi_word(img, at):
    return struct.unpack('<I', img.r(at, 4))[0]


def dvd_cases(img):
    out = {}
    # dvd_nv_uop_ctl_check(uop, r1, cell): its context through the GOT as the code computes it
    lit1, lit2 = navi_word(img, 0x2a37c6ec), navi_word(img, 0x2a37c6f0)
    got = (lit1 + 0x2a37c67a) & 0xffffffff
    ctxs = navi_word(img, (got + lit2) & 0xffffffff)
    nv = SCRATCH + 0x1000
    img.w(ctxs + 0xc, struct.pack('<I', nv))
    img.w(0x2a3b158f, b'\x02')                                       # two cells in the PGC
    for name, vobu, pgc, cell, uop in (('D1', 0x100, 0, 1, 0x100), ('D2', 0, 0x100, 1, 0x100),
                                       ('Dcell', 0, 0, 2, 0x10000), ('Dnone', 0, 0, 1, 0x100)):
        img.w(nv, b'\0' * 0x40); img.w(nv + 0x35, struct.pack('<I', vobu))   # 0x2a3898a8 assembles it little-endian
        img.w(0x2a3b1594, struct.pack('<I', pgc))
        img.w(0x2a3b2899, b'\0'); img.w(0x2a3b2899 + 0x18, b'\x20')  # cell 2: access restricted
        img.reg('r0', uop); img.reg('r1', 0); img.reg('r2', cell)
        pc = img.run(0x2a37c670, {RET})
        out[name] = (pc, '%08x' % img.reg('r0'))
    # D3: PTT search with the title's UOP1 set: the refusal branch or on
    img.w(SCRATCH + 0x2000, b'\x02')
    img.reg('r0', SCRATCH + 0x2000)
    out['D3'] = (img.run(0x2a37cbce, {0x2a37cbd4, 0x2a37cc2c}), '')
    # D4: time search with the title's UOP0 set (param 2 = 0): the refusal or the call, and its r1
    for name, tt in (('D4', b'\x01'), ('D4n', b'\x00')):
        img.w(SCRATCH + 0x2100, tt); img.w(SCRATCH + 0x2200, b'\0' * 4)
        img.reg('r0', SCRATCH + 0x2100); img.reg('r7', 0); img.reg('r8', SCRATCH + 0x2200); img.reg('r1', 0x77)
        pc = img.run(0x2a37ce76, {0x2a37ce8a, 0x2a37ceda})
        out[name] = (pc, '%x' % img.reg('r1'))
    # D5: DVD_Current_UOP_CTL with both masks set, an unrestricted and a restricted cell
    for lock in (0x2a38a0f4, 0x2a38a13c):
        img.w(lock, b'\x70\x47')                                     # bx lr: the lock is not this test's
    state, vobu_cache, cellno = 0x2a3b4808, 0x2a3b45b8, 0x2a3b48e8
    for name, cell in (('D5', 1), ('D5cell', 2)):
        img.w(state, struct.pack('<I', 0x00000400)); img.w(vobu_cache, struct.pack('<I', 0x1000))
        img.w(0x2a3b1594, struct.pack('<I', 0x200))
        img.w(SCRATCH + 0x3000, bytes([SENTINEL]) * 4)
        img.reg('r0', SCRATCH + 0x3000)
        # the cell number the function reads (ldrh [x,#0x84] through the GOT): written where it reads it
        img.w(cellno, struct.pack('<H', cell))
        pc = img.run(0x2a3702b8, {RET})
        out[name] = (pc, '%08x/%08x' % (img.reg('r0'), struct.unpack('<I', img.r(SCRATCH + 0x3000, 4))[0]))
    return out


# what each case must show: (pc, value) with the stock bytes and with unlock
WANT = {
    'S1': ((0xe35c2, '0807060504030201'), (0xe35c2, '0000000000000000')),
    'S2': ((0xe46ec, '0807060504030201'), (0xe46ec, '0000000000000000')),
    'S3': ((0xb2f56, '0807060504030201'), (0xb2f56, '0000000000000000')),
    'S4': ((0xd88e4, 'af'), (0xd88e4, 'a9')),
    'S4n': ((0xd88e4, 'ae'), (0xd88e4, 'a8')),
    'S5': ((0xd4b1e, '0701010101'), (0xd4b1e, '0700000101')),
    'D1': ((RET, 'a008000f'), (RET, '00000000')),
    'D2': ((RET, 'a008000f'), (RET, '00000000')),
    'Dcell': ((RET, 'a008000f'), (RET, 'a008000f')),
    'Dnone': ((RET, '00000000'), (RET, '00000000')),
    'D3': ((0x2a37cc2c, ''), (0x2a37cbd4, '')),
    'D4': ((0x2a37ceda, '1'), (0x2a37ce8a, '0')),
    'D4n': ((0x2a37ce8a, '0'), (0x2a37ce8a, '0')),
    'D5': ((RET, '00000000/00001200'), (RET, '00000000/00000000')),
    'D5cell': ((RET, '00000000/00031200'), (RET, '00000000/00030000')),
}


def digest_ok(path, want):
    import hashlib
    return hashlib.sha256(path.read_bytes()).hexdigest() == want


def main():
    fws = firmware_dirs()
    try:
        import unicorn  # noqa: F401
        import elftools  # noqa: F401
    except ImportError as e:
        print('uop_emulation_test skipped (%s)' % e)
        return 0
    if set(fws) != {'1.82', '1.85'}:
        print('uop_emulation_test skipped (set UB820_FIRMWARE_DIR and UB820_FIRMWARE_DIR_185)')
        return 0
    bad = 0; runs = 0; covered = set()
    for ver, fw in sorted(fws.items()):
        for kind, cases in (('bd', bd_cases), ('dvd', dvd_cases)):
            m, sites = sites_of(MANIFESTS[kind], ver)
            path = fw / m['program'] if kind == 'bd' else fw.parent / 'lib' / Path(m['module']).name
            var = next((v for v in [m] + m.get('variants', []) if v.get('firmware', '1.82') == ver), None)
            if not var or not digest_ok(fw / m['program'], var['sha256']) or (kind == 'dvd' and not digest_ok(path, var['module_sha256'])):
                bad += 1
                print('FAIL %s %s: the extract is not the %s build the manifest pins' % (ver, kind, ver))
                continue
            seen = {}
            for k, choice in enumerate(('stock', 'unlock')):
                got = cases(Image(path, sites, choice))
                want_names = {n for n in WANT if (n[0] == 'S') == (kind == 'bd')}
                if set(got) != want_names:
                    bad += 1
                    print('FAIL %s %s %s: cases %s, want %s' % (ver, kind, choice, sorted(got), sorted(want_names)))
                for name, value in got.items():
                    want = WANT[name][k]
                    runs += 1
                    if value != want:
                        bad += 1
                        print('FAIL %s %s %s %s: got pc=%s %s, want pc=%#x %s' % (ver, kind, name, choice, hex(value[0]) if value[0] else None, value[1], want[0], want[1]))
                    seen.setdefault(name, []).append(value)
            covered |= {x['name'] for x in sites}
            print('%s %s: %s' % (ver, kind, ', '.join('%s stock %s -> unlock %s' % (n, v[0][1] or hex(v[0][0]), v[1][1] or hex(v[1][0])) for n, v in sorted(seen.items()))))
    want_sites = {'pl_mask', 'pi_mask', 'page_mask', 'mobj_masks', 'bdjo_masks', 'vobu_gate', 'pgc_gate', 'ptt_uop', 'time_uop', 'report'}
    if covered != want_sites:
        bad += 1
        print('FAIL the manifests name %s, the cases cover %s' % (sorted(covered), sorted(want_sites)))
    if bad:
        print('uop_emulation_test FAILED: %d of %d' % (bad, runs))
        return 1
    print('uop_emulation_test passed: %d runs, the 10 sites on the real code of 1.82 and 1.85: stock shows every disc mask, unlock none; resume, HAVi/mouse fields and the DVD cell restriction kept' % runs)
    return 0


if __name__ == '__main__':
    sys.exit(main())
