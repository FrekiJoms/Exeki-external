import ctypes as C, struct, sys
k32 = C.WinDLL('kernel32', use_last_error=True)
PID = int(sys.argv[1]) if len(sys.argv) > 1 else 23260
class ME(C.Structure):
    _fields_ = [('dwSize', C.c_ulong), ('th32ModuleID', C.c_ulong), ('th32ProcessID', C.c_ulong),
                ('GlblcntUsage', C.c_ulong), ('ProccntUsage', C.c_ulong), ('modBaseAddr', C.c_void_p),
                ('modBaseSize', C.c_ulong), ('hModule', C.c_void_p), ('szModule', C.c_wchar*256),
                ('szExePath', C.c_wchar*260)]
def module_base(pid):
    snap = k32.CreateToolhelp32Snapshot(0x18, pid)
    me = ME(); me.dwSize = C.sizeof(me); base = None
    if k32.Module32FirstW(snap, C.byref(me)):
        while True:
            if me.szModule.lower() == 'robloxplayerbeta.exe':
                base = int(me.modBaseAddr); break
            if not k32.Module32NextW(snap, C.byref(me)): break
    k32.CloseHandle(snap)
    return base
h = k32.OpenProcess(0x410, False, PID)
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
base = module_base(PID)
fake = u64(base + 0x9B1EF88); dm = u64(fake + 0x1F8) if fake else None
cont = u64(dm + 0x70) if dm else None
vs = u64(cont) if cont else None; ve = u64(cont + 8) if cont else None
SC = None
for i in range(min((ve - vs) // 0x10, 400)):
    p = u64(vs + i * 0x10)
    if p and classname(p) == 'ScriptContext':
        SC = p; break
print('pid', PID, 'SC', hex(SC or 0), flush=True)
def plausible(p):
    return p is not None and 0x10000 <= p < 0x800000000000 and (p & 7) == 0 and not (base <= p < base + 0x20000000)
def is_shared(S):
    return plausible(S) and u64(S + 0x28) == SC
H = u64(SC + 0x768)
print('holder', hex(H or 0), flush=True)
hb = rp(H, 0x1000) or b''
cands = {}
for idx in range(0, min(len(hb), 0x1000) - 7, 0x80):
    for foff in (0x00, 0x40):
        v = struct.unpack_from('<Q', hb, idx + foff)[0]
        if plausible(v):
            cands.setdefault(v, []).append((idx, foff))
print('holder thread-ptr candidates:', len(cands), flush=True)
def belongs(raw):
    for uoff in range(0, 0x90, 8):
        ud = struct.unpack_from('<Q', raw, uoff)[0]
        if not plausible(ud): continue
        if is_shared(u64(ud + 0x18)):
            return uoff
    return None
def backlink_wide(G, targets, span=0x6000):
    if not plausible(G): return []
    gb = rp(G, span) or b''
    hits = []
    tset = {t: None for t in targets}
    for off in range(0, len(gb) - 7, 8):
        v = struct.unpack_from('<Q', gb, off)[0]
        if v in tset:
            hits.append((off, v))
    return hits
threads = {}
for v, refs in cands.items():
    raw = rp(v, 0x90) or b''
    if len(raw) < 0x88: continue
    bel = belongs(raw)
    if bel is None: continue
    threads[v] = (refs, bel, raw)
print('belongs-validated threads:', len(threads), flush=True)
for v, (refs, bel, raw) in list(threads.items())[:40]:
    print('thread %s refs=%s bel@0x%x hdr=%s f18=%s f60=%s f68=%s' % (
        hex(v), refs[:3], bel, raw[:8].hex(),
        hex(struct.unpack_from('<Q', raw, 0x18)[0]),
        hex(struct.unpack_from('<Q', raw, 0x60)[0]),
        hex(struct.unpack_from('<Q', raw, 0x68)[0])), flush=True)
targets = list(threads.keys())
const_fields = {}
for v, (refs, bel, raw) in threads.items():
    for foff in (0x18, 0x68, 0x20):
        gv = struct.unpack_from('<Q', raw, foff)[0]
        if plausible(gv):
            const_fields.setdefault(gv, set()).add(foff)
print('const-field targets to backlink-scan:', len(const_fields), flush=True)
for gv, foffs in const_fields.items():
    hits = backlink_wide(gv, targets)
    for off, tv in hits:
        print('BACKLINK-WIDE field@%s of %s (.+0x%x) -> %s' % (
            sorted(hex(x) for x in foffs), hex(gv), off, hex(tv)), flush=True)
print('DONE', flush=True)
