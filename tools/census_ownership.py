"""Reverse ownership census for Roblox 0.750 lua_State discovery (read-only RPM).

Run while Roblox is IN-GAME and STABLE (processes churn every few minutes;
ExtraSpaces are short-lived, so thread dumps happen inline during the scan):
    python tools/census_ownership.py <pid>

Chain: SC refs -> Shared candidates (scriptContext@+0x28) -> top Shared by
refcount -> ExtraSpaces (shared@+0x18) -> thread candidates storing the
ExtraSpace base pointer. Dumps header-passing candidates (both base shifts)
and tests global->mainthread backlinks.

Findings so far (PID 9656, 2026-12-11): ExtraSpace pool stride 0xC0,
top Shared ~2600 refs in-game, stored ExtraSpace ptr at thread+0x60/+0x68
(shift ambiguity to resolve from dumps), global@+0x70 candidate field.
"""
import ctypes as C, struct, sys
import numpy as np
from collections import defaultdict
k32 = C.WinDLL('kernel32', use_last_error=True)

class ME(C.Structure):
    _fields_ = [('dwSize', C.c_ulong), ('th32ModuleID', C.c_ulong), ('th32ProcessID', C.c_ulong),
                ('GlblcntUsage', C.c_ulong), ('ProccntUsage', C.c_ulong), ('modBaseAddr', C.c_void_p),
                ('modBaseSize', C.c_ulong), ('hModule', C.c_void_p), ('szModule', C.c_wchar*256),
                ('szExePath', C.c_wchar*260)]
class MBI(C.Structure):
    _fields_ = [('BaseAddress', C.c_void_p), ('AllocationBase', C.c_void_p), ('AllocationProtect', C.c_ulong),
                ('__alignment1', C.c_ulong), ('RegionSize', C.c_size_t), ('State', C.c_ulong),
                ('Protect', C.c_ulong), ('Type', C.c_ulong)]

def main():
    pid = int(sys.argv[1]) if len(sys.argv) > 1 else 0
    if not pid:
        # auto-detect first RobloxPlayerBeta pid
        snap = k32.CreateToolhelp32Snapshot(0x2, 0)
        class PE32(C.Structure):
            _fields_ = [('dwSize', C.c_ulong), ('cntUsage', C.c_ulong), ('th32ProcessID', C.c_ulong),
                        ('th32DefaultHeapID', C.c_void_p), ('th32ModuleID', C.c_ulong),
                        ('cntThreads', C.c_ulong), ('th32ParentProcessID', C.c_ulong),
                        ('pcPriClassBase', C.c_long), ('dwFlags', C.c_ulong), ('szExeFile', C.c_wchar*260)]
        pe = PE32(); pe.dwSize = C.sizeof(pe)
        if k32.Process32FirstW(snap, C.byref(pe)):
            while True:
                if pe.szExeFile.lower() == 'robloxplayerbeta.exe':
                    pid = int(pe.th32ProcessID); break
                if not k32.Process32NextW(snap, C.byref(pe)): break
        k32.CloseHandle(snap)
    if not pid:
        print('no RobloxPlayerBeta process found'); return

    def module_base(p):
        snap = k32.CreateToolhelp32Snapshot(0x18, p)
        me = ME(); me.dwSize = C.sizeof(me); base = None
        if k32.Module32FirstW(snap, C.byref(me)):
            while True:
                if me.szModule.lower() == 'robloxplayerbeta.exe':
                    base = int(me.modBaseAddr); break
                if not k32.Module32NextW(snap, C.byref(me)): break
        k32.CloseHandle(snap)
        return base

    h = k32.OpenProcess(0x410, False, pid)
    if not h:
        print('cannot open pid', pid); return
    def rp(va, n=8):
        if not va: return None
        b = C.create_string_buffer(n); got = C.c_size_t(0)
        if not k32.ReadProcessMemory(h, C.c_void_p(va), b, n, C.byref(got)): return None
        return b.raw[:got.value]
    def u64(va):
        b = rp(va, 8)
        return struct.unpack('<Q', b)[0] if b and len(b) == 8 else None
    def rstr(va, maxlen=128):
        b = rp(va, maxlen) if va else None
        if not b: return None
        z = b.find(b'\x00')
        return (b[:z] if z >= 0 else b).decode('utf-8', 'replace')
    def classname(inst):
        cd = u64(inst + 0x18)
        return rstr(u64(cd + 0x8) or 0) if cd else None

    base = module_base(pid)
    if not base:
        print('pid', pid, 'not live roblox'); return
    fake = u64(base + 0x9B1EF88); dm = u64(fake + 0x1F8) if fake else None
    cont = u64(dm + 0x70) if dm else None
    vs = u64(cont) if cont else None; ve = u64(cont + 8) if cont else None
    SC = None
    for i in range(min((ve - vs) // 0x10, 400)):
        p = u64(vs + i * 0x10)
        if p and classname(p) == 'ScriptContext':
            SC = p; print('SC idx', i, hex(SC), flush=True); break
    print('pid', pid, 'base', hex(base), 'SC', hex(SC or 0),
          'GameLoaded@0x5d0=', u64(dm + 0x5d0) if dm else None, flush=True)
    if not SC:
        print('no SC (menu index>400 or layout changed)'); return

    def plausible(p):
        return p is not None and 0x10000 <= p < 0x800000000000 and (p & 7) == 0 and not (base <= p < base + 0x20000000)

    regions = []
    addr = 0; mbi = MBI()
    while addr < 0x800000000000:
        r = k32.VirtualQueryEx(h, C.c_void_p(addr), C.byref(mbi), C.sizeof(mbi))
        if not r: break
        ra = int(mbi.BaseAddress or 0); rs = int(mbi.RegionSize)
        if rs == 0: break
        prot = mbi.Protect
        if mbi.State == 0x1000 and not (prot & 0x101) and (prot & 0x4C) and rs <= 0x20000000:
            if not (ra >= base and ra < base + 0x20000000):
                regions.append((ra, rs))
        addr = ra + rs
    print('regions:', len(regions), 'MB:', sum(s for _, s in regions) // (1024 * 1024), flush=True)

    def scan_map(tmap, label, on_hit=None):
        # tmap: dict value -> tag. Returns dict tag -> [occ addrs]. on_hit(tag, occ, value) inline.
        vals = np.array(sorted(tmap.keys()), dtype=np.uint64)
        occs = defaultdict(list); CH = 8 * 1024 * 1024
        for ri, (ra, rs) in enumerate(regions):
            done = 0
            while done < rs:
                want = min(CH, rs - done)
                buf = rp(ra + done, want)
                if buf:
                    n = (len(buf) // 8) * 8
                    if n:
                        arr = np.frombuffer(buf[:n], dtype='<u8')
                        idx = np.flatnonzero(np.isin(arr, vals))
                        for j in idx:
                            O = ra + done + int(j) * 8; V = int(arr[j]); tag = tmap[V]
                            occs[tag].append(O)
                            if on_hit: on_hit(tag, O, V)
                done += want
            if ri % 200 == 0:
                print('%s %d/%d occs=%d' % (label, ri, len(regions), sum(len(v) for v in occs.values())), flush=True)
        print('%s done tags=%d' % (label, len(occs)), flush=True)
        return occs

    o1 = scan_map({SC: 'SC'}, 'pass1 SCrefs')
    shared_cands = sorted({o - 0x28 for o in o1.get('SC', []) if plausible(o - 0x28)})
    print('Shared candidates:', len(shared_cands), flush=True)
    if not shared_cands:
        return
    o2 = scan_map({s: s for s in shared_cands}, 'pass2 SharedRefs')
    ranked = sorted(o2.items(), key=lambda kv: -len(kv[1]))
    for val, occs_ in ranked[:5]:
        print('  shared %s refs=%d' % (hex(val), len(occs_)), flush=True)
    top_shared, top_occs = ranked[0]
    print('TOP shared', hex(top_shared), 'refs', len(top_occs), flush=True)

    def backlink(G, selfp):
        if not plausible(G): return None
        gb = rp(G, 0x600) or b''
        for off in range(0, len(gb) - 7, 8):
            if struct.unpack_from('<Q', gb, off)[0] == selfp:
                return off
        return None

    state = {'shown': 0, 'seenB': set()}
    def on_thread(tag, O, S):
        T = O - 0x68
        if T in state['seenB']: return
        state['seenB'].add(T)
        win = rp(T - 0x10, 0xC0) or b''
        if len(win) < 0xC0: return
        okT = win[8] == 9 or win[9] == 9 or win[16] == 9
        okT8 = win[16] == 9 or win[17] == 9 or win[24] == 9
        if not (okT or okT8): return
        state['shown'] += 1
        print('=== thread occ=%s storedX=%s T=%s okT=%s okT8=%s hdrT=%s ===' % (
            hex(O), hex(S), hex(T), okT, okT8, win[8:24].hex()), flush=True)
        for o in range(0, 0xC0 - 7, 8):
            print('  T%+4d %s' % (o - 0x10, hex(struct.unpack_from('<Q', win, o)[0])), flush=True)
        for nm, BB in (('T', T), ('T+8', T + 8)):
            base_idx = BB - (T - 0x10)
            for goff in range(0, 0x90, 8):
                gi = base_idx + goff
                if gi + 8 > len(win): continue
                gv = struct.unpack_from('<Q', win, gi)[0]
                if plausible(gv):
                    bl = backlink(gv, BB)
                    if bl is not None:
                        print('  BACKLINK %s field@+0x%x -> %s mainthread@+0x%x' % (nm, goff, hex(gv), bl), flush=True)

    targets = {}
    for occ in top_occs:
        t = occ - 0x18
        if plausible(t) and t not in targets:
            targets[t] = t
    print('thread targets:', len(targets), flush=True)
    scan_map(targets, 'pass3 inline threads', on_hit=on_thread)
    print('DONE shown', state['shown'], flush=True)

if __name__ == '__main__':
    main()
