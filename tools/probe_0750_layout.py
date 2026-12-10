"""One-shot read-only derivation probe for Roblox 0.750 lua_State discovery.

Run while Roblox is IN-GAME (not menu). Read-only RPM only: no injection,
no thread suspension. Single fast pass:
  1. Find ScriptContext via FakeDataModel children walk.
  2. Dump objects stored plaintext at SC+0x768/+0x770 (present in every
     observed process) + two-hop search for SC back-references.
  3. VMValue/xor-low/per-half decrypt matrix over SC[0..0x2000] with
     generalized ownership validation (any userdata offset ->
     +0x18 shared -> SC at any offset 0x0..0x40).
"""
import ctypes as C, struct, sys
k32 = C.WinDLL('kernel32', use_last_error=True)

class ME(C.Structure):
    _fields_ = [('dwSize', C.c_ulong), ('th32ModuleID', C.c_ulong), ('th32ProcessID', C.c_ulong),
                ('GlblcntUsage', C.c_ulong), ('ProccntUsage', C.c_ulong), ('modBaseAddr', C.c_void_p),
                ('modBaseSize', C.c_ulong), ('hModule', C.c_void_p), ('szModule', C.c_wchar*256),
                ('szExePath', C.c_wchar*260)]

class PE32(C.Structure):
    _fields_ = [('dwSize', C.c_ulong), ('cntUsage', C.c_ulong), ('th32ProcessID', C.c_ulong),
                ('th32DefaultHeapID', C.c_void_p), ('th32ModuleID', C.c_ulong),
                ('cntThreads', C.c_ulong), ('th32ParentProcessID', C.c_ulong),
                ('pcPriClassBase', C.c_long), ('dwFlags', C.c_ulong), ('szExeFile', C.c_wchar*260)]

def find_processes():
    out = []
    snap = k32.CreateToolhelp32Snapshot(0x2, 0)
    pe = PE32(); pe.dwSize = C.sizeof(pe)
    if k32.Process32FirstW(snap, C.byref(pe)):
        while True:
            if pe.szExeFile.lower() == 'robloxplayerbeta.exe':
                out.append(int(pe.th32ProcessID))
            if not k32.Process32NextW(snap, C.byref(pe)):
                break
    k32.CloseHandle(snap)
    return out

def module_base(pid):
    snap = k32.CreateToolhelp32Snapshot(0x18, pid)
    me = ME(); me.dwSize = C.sizeof(me)
    base = None
    if k32.Module32FirstW(snap, C.byref(me)):
        while True:
            if me.szModule.lower() == 'robloxplayerbeta.exe':
                base = int(me.modBaseAddr)
                break
            if not k32.Module32NextW(snap, C.byref(me)):
                break
    k32.CloseHandle(snap)
    return base

def make_io(pid):
    h = k32.OpenProcess(0x410, False, pid)
    def rp(va, n=8):
        if not va: return None
        b = C.create_string_buffer(n); got = C.c_size_t(0)
        if not k32.ReadProcessMemory(h, C.c_void_p(va), b, n, C.byref(got)):
            return None
        return b.raw[:got.value]
    def u64(va):
        b = rp(va, 8)
        return struct.unpack('<Q', b)[0] if b and len(b) == 8 else None
    return h, rp, u64

def rstr(rp, u64, va, maxlen=128):
    b = rp(va, maxlen) if va else None
    if not b: return None
    z = b.find(b'\x00')
    return (b[:z] if z >= 0 else b).decode('utf-8', 'replace')

def classname(rp, u64, inst):
    cd = u64(inst + 0x18)
    return rstr(rp, u64, u64(cd + 0x8) or 0) if cd else None

def find_sc(pid, base, rp, u64):
    fake = u64(base + 0x9B1EF88); dm = u64(fake + 0x1F8) if fake else None
    cont = u64(dm + 0x70) if dm else None
    vs = u64(cont) if cont else None; ve = u64(cont + 8) if cont else None
    if not (vs and ve and ve > vs):
        return None
    for i in range(min((ve - vs) // 0x10, 400)):
        p = u64(vs + i * 0x10)
        if p and classname(rp, u64, p) == 'ScriptContext':
            return p
    return None

def belongs_gen(rp, u64, L, SC):
    raw = rp(L, 0x88)
    if not raw or len(raw) < 0x80:
        return None
    for uoff in range(0, 0x88, 8):
        ud = struct.unpack_from('<Q', raw, uoff)[0]
        if not ud: continue
        sh = u64(ud + 0x18)
        if not sh: continue
        for soff in range(0, 0x48, 8):
            if u64(sh + soff) == SC:
                return (uoff, soff, raw)
    return None

def dump_obj(rp, va, n, tag):
    buf = rp(va, n) or b''
    print('=== %s %s hdr=%s ===' % (tag, hex(va), buf[:16].hex()), flush=True)
    for o in range(0, len(buf) - 7, 8):
        print('  +0x%02x %s' % (o, hex(struct.unpack_from('<Q', buf, o)[0])), flush=True)
    return buf

def two_hop(rp, raw, SC):
    for foff in range(0, len(raw) - 7, 8):
        P = struct.unpack_from('<Q', raw, foff)[0]
        if not P or P < 0x10000000000 or P >= 0x30000000000:
            continue
        pb = rp(P, 0x80) or b''
        for soff in range(0, len(pb) - 7, 8):
            if struct.unpack_from('<Q', pb, soff)[0] == SC:
                print('  field+0x%x -> %s ; SC at +%x' % (foff, hex(P), soff), flush=True)

def main():
    pids = [int(sys.argv[1])] if len(sys.argv) > 1 else find_processes()
    for pid in pids:
        base = module_base(pid)
        if not base:
            print('pid', pid, 'no module base (dead?)', flush=True)
            continue
        h, rp, u64 = make_io(pid)
        SC = find_sc(pid, base, rp, u64)
        print('pid', pid, 'base', hex(base), 'SC', hex(SC or 0), flush=True)
        if not SC:
            continue
        # Plaintext slots observed in every process
        for soff in (0x768, 0x770):
            target = u64(SC + soff)
            print('SC+0x%x stored -> %s' % (soff, hex(target or 0)), flush=True)
            if target:
                raw = dump_obj(rp, target, 0x200, 'slot-object')
                print(' two-hop from slot object:', flush=True)
                two_hop(rp, raw, SC)
        # Decrypt matrix over SC[0..0x2000]
        scb = rp(SC, 0x2000) or b''
        M32 = 0xFFFFFFFF; M64 = 0xFFFFFFFFFFFFFFFF
        hits = 0
        for off in range(0, len(scb) - 7, 8):
            stored = struct.unpack_from('<Q', scb, off)[0]
            if not stored: continue
            slot = SC + off
            e0 = stored & M32; e1 = (stored >> 32) & M32
            keyings = [('slot', slot), ('base', SC), ('off', off), ('zero', 0)]
            for kname, key in keyings:
                ka = key & M32; kb = (key >> 32) & M32
                plains = [
                    ('perhalf b-a', ((e1 - kb) & M32) << 32 | ((e0 - ka) & M32)),
                    ('perhalf a+b', (((kb + e1) & M32) << 32) | ((ka + e0) & M32)),
                    ('perhalf a^b', ((kb ^ e1) << 32) | (ka ^ e0)),
                    ('perhalf a-b', (((ka - e0) & M32) << 32) | ((kb - e1) & M32)),
                    ('full sub', (stored - key) & M64),
                    ('full add', (stored + key) & M64),
                    ('full xor', stored ^ key),
                    ('full revsub', (key - stored) & M64),
                    ('plain', stored),
                ]
                for opname, plain in plains:
                    if plain < 0x10000 or plain >= 0x800000000000:
                        continue
                    raw = rp(plain, 0x88)
                    if not raw or len(raw) < 0x80:
                        continue
                    if raw[1] != 9 and raw[8] != 9 and raw[0] != 9:
                        continue
                    bel = belongs_gen(rp, u64, plain, SC)
                    if bel:
                        hits += 1
                        print('FOUND slot+0x%x key=%s op=%s plain=%s belongs(ud=0x%x,sc=0x%x) hdr=%s' % (
                            off, kname, opname, hex(plain), bel[0], bel[1], raw[:16].hex()), flush=True)
                        for o in range(0, 0x80, 8):
                            print('   +0x%02x %s' % (o, hex(struct.unpack_from('<Q', raw, o)[0])), flush=True)
                        if hits >= 3:
                            print('DONE capped', flush=True)
                            return
        print('decrypt hits', hits, flush=True)
        print('DONE', flush=True)
        return

if __name__ == '__main__':
    main()
