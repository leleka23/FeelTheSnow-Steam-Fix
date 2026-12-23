"""
Feel The Snow - runtime patcher / launcher.

Starts the game suspended, applies byte patches to its in-memory image, then
resumes it.  Nothing on disk is modified, so Steam file validation stays happy.

Patch file format (JSON):
{
  "exe": "C:\\Program Files (x86)\\Steam\\steamapps\\common\\Feel The Snow\\FeelTheSnow.exe",
  "image_base": "0x400000",
  "patches": [
    { "name": "example", "va": "0x9692b0", "old": "0F 84 12 00 00 00", "new": "90 90 90 90 90 90" }
  ]
}

Usage:
  py fst_patch.py patches.json [--dry-run] [--no-launch]
  py fst_patch.py patches.json --write-disk     # permanent patch (keeps a .bak)
  py fst_patch.py patches.json --restore        # put the original exe back
  py fst_patch.py patches.json --status         # show patch state of a running game
  py fst_patch.py patches.json --smoke 10       # launch, wait 10s, report, close

Launcher flags (optional):
  --exe PATH        override the exe path from patches.json
  --args "STR"      extra command line passed to the game, e.g. "-novb -sleepmargin 1"
"""
import ctypes, ctypes.wintypes as wt, json, os, sys, time

k32 = ctypes.WinDLL('kernel32', use_last_error=True)

CREATE_SUSPENDED = 0x00000004
PROCESS_ALL_ACCESS = 0x1F0FFF
MEM_COMMIT = 0x1000
PAGE_EXECUTE_READWRITE = 0x40
PAGE_READWRITE = 0x04
TH32CS_SNAPMODULE = 0x00000008
TH32CS_SNAPMODULE32 = 0x00000010
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value


class STARTUPINFOA(ctypes.Structure):
    _fields_ = [
        ('cb', wt.DWORD), ('lpReserved', wt.LPSTR), ('lpDesktop', wt.LPSTR),
        ('lpTitle', wt.LPSTR), ('dwX', wt.DWORD), ('dwY', wt.DWORD),
        ('dwXSize', wt.DWORD), ('dwYSize', wt.DWORD), ('dwXCountChars', wt.DWORD),
        ('dwYCountChars', wt.DWORD), ('dwFillAttribute', wt.DWORD), ('dwFlags', wt.DWORD),
        ('wShowWindow', wt.WORD), ('cbReserved2', wt.WORD), ('lpReserved2', ctypes.c_void_p),
        ('hStdInput', wt.HANDLE), ('hStdOutput', wt.HANDLE), ('hStdError', wt.HANDLE),
    ]


class PROCESS_INFORMATION(ctypes.Structure):
    _fields_ = [('hProcess', wt.HANDLE), ('hThread', wt.HANDLE),
                ('dwProcessId', wt.DWORD), ('dwThreadId', wt.DWORD)]


class MODULEENTRY32(ctypes.Structure):
    _fields_ = [('dwSize', wt.DWORD), ('th32ModuleID', wt.DWORD), ('th32ProcessID', wt.DWORD),
                ('GlblcntUsage', wt.DWORD), ('ProccntUsage', wt.DWORD),
                ('modBaseAddr', ctypes.c_void_p), ('modBaseSize', wt.DWORD),
                ('hModule', wt.HMODULE), ('szModule', wt.CHAR * 256),
                ('szExePath', wt.CHAR * 260)]


def parse_bytes(s):
    return bytes(int(x, 16) for x in s.split())


def va_to_file_offset(data, pe, img_base, va):
    rva = va - img_base
    for s in pe.sections:
        start = s.VirtualAddress
        size = max(s.Misc_VirtualSize, s.SizeOfRawData)
        if start <= rva < start + size:
            return s.PointerToRawData + (rva - start)
    return None


def module_base_from_peb(hprocess):
    """Return the 32-bit image base of a WOW64 process even before its loader
    has populated the module list (i.e. while created suspended)."""
    ntdll = ctypes.WinDLL('ntdll')
    peb32 = ctypes.c_void_p(0)
    ret = ctypes.c_ulong(0)
    # ProcessWow64Information = 26 -> returns the 32-bit PEB address
    status = ntdll.NtQueryInformationProcess(hprocess, 26, ctypes.byref(peb32),
                                             ctypes.sizeof(peb32), ctypes.byref(ret))
    if status != 0 or not peb32.value:
        return None
    buf = ctypes.create_string_buffer(4)
    n = ctypes.c_size_t()
    if not k32.ReadProcessMemory(hprocess, ctypes.c_void_p(peb32.value + 8), buf, 4, ctypes.byref(n)):
        return None
    return int.from_bytes(buf.raw[:4], 'little')


def module_base(pid, exe_path, hprocess=None):
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid)
    if snap != INVALID_HANDLE_VALUE:
        me = MODULEENTRY32()
        me.dwSize = ctypes.sizeof(MODULEENTRY32)
        target = os.path.basename(exe_path).lower()
        try:
            ok = k32.Module32First(snap, ctypes.byref(me))
            while ok:
                name = me.szModule.decode(errors='replace').lower()
                if name == target:
                    return me.modBaseAddr, me.modBaseSize
                ok = k32.Module32Next(snap, ctypes.byref(me))
        finally:
            k32.CloseHandle(snap)
    if hprocess is not None:
        b = module_base_from_peb(hprocess)
        if b:
            return b, 0
    raise RuntimeError('module not found in process')


def process_id_by_name(name):
    snap = k32.CreateToolhelp32Snapshot(2, 0)  # TH32CS_SNAPPROCESS
    if snap == INVALID_HANDLE_VALUE:
        return []
    class PE32(ctypes.Structure):
        _fields_ = [('dwSize', wt.DWORD), ('cntUsage', wt.DWORD), ('th32ProcessID', wt.DWORD),
                    ('th32DefaultHeapID', ctypes.c_void_p), ('th32ModuleID', wt.DWORD),
                    ('cntThreads', wt.DWORD), ('th32ParentProcessID', wt.DWORD),
                    ('pcPriClassBase', ctypes.c_long), ('dwFlags', wt.DWORD),
                    ('szExeFile', ctypes.c_char * 260)]
    pe = PE32()
    pe.dwSize = ctypes.sizeof(PE32)
    out = []
    try:
        ok = k32.Process32First(snap, ctypes.byref(pe))
        while ok:
            if pe.szExeFile.decode(errors='replace').lower() == name.lower():
                out.append(pe.th32ProcessID)
            ok = k32.Process32Next(snap, ctypes.byref(pe))
    finally:
        k32.CloseHandle(snap)
    return out


def status(cfg):
    exe = cfg['exe']
    img_base = int(cfg.get('image_base', '0x400000'), 16)
    pids = process_id_by_name(os.path.basename(exe))
    if not pids:
        print('FeelTheSnow.exe is not running.')
        return 1
    PROCESS_QUERY_INFORMATION = 0x0400
    PROCESS_VM_READ = 0x0010
    for pid in pids:
        hp = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
        if not hp:
            print(f'pid {pid}: cannot open')
            continue
        try:
            base, _ = module_base(pid, exe, hp)
            print(f'pid {pid} base {base:#x}')
            for p in cfg['patches']:
                va = int(p['va'], 16)
                old = parse_bytes(p['old'])
                new = parse_bytes(p['new'])
                addr = base + (va - img_base)
                buf = ctypes.create_string_buffer(len(old))
                n = ctypes.c_size_t()
                if not k32.ReadProcessMemory(hp, ctypes.c_void_p(addr), buf, len(old), ctypes.byref(n)):
                    print(f"  {p['name']:<40} read failed")
                    continue
                cur = buf.raw[:n.value]
                state = 'PATCHED' if cur == new else ('original' if cur == old else 'UNKNOWN ' + cur.hex(' '))
                print(f"  {p['name']:<40} {state}")
        finally:
            k32.CloseHandle(hp)
    return 0


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    cfg = json.load(open(sys.argv[1], encoding='utf-8'))
    dry = '--dry-run' in sys.argv
    no_launch = '--no-launch' in sys.argv
    smoke = 0
    if '--smoke' in sys.argv:
        i = sys.argv.index('--smoke')
        smoke = int(sys.argv[i + 1]) if i + 1 < len(sys.argv) else 8

    exe = cfg['exe']
    if '--exe' in sys.argv:
        i = sys.argv.index('--exe')
        if i + 1 < len(sys.argv):
            exe = sys.argv[i + 1]
    extra_args = ''
    if '--args' in sys.argv:
        i = sys.argv.index('--args')
        if i + 1 < len(sys.argv):
            extra_args = sys.argv[i + 1].strip()
    img_base = int(cfg.get('image_base', '0x400000'), 16)
    patches = cfg['patches']

    if '--status' in sys.argv:
        return status(dict(cfg, exe=exe))

    # sanity: verify the original bytes are present in the file image
    import pefile
    with open(exe, 'rb') as f:
        disk = f.read()
    pe = pefile.PE(data=disk, fast_load=True)
    write_disk = '--write-disk' in sys.argv
    restore = '--restore' in sys.argv
    if restore:
        bak = exe + '.bak'
        if not os.path.exists(bak):
            print(f'No backup found at {bak}')
            return 2
        import shutil
        shutil.copy2(bak, exe)
        print(f'Restored original exe from {bak}')
        return 0
    print(f'{len(patches)} patch(es) for {exe}')
    bad = 0
    already = 0
    for p in patches:
        va = int(p['va'], 16)
        old = parse_bytes(p['old'])
        new = parse_bytes(p['new'])
        assert len(old) == len(new), p['name']
        off = va_to_file_offset(disk, pe, img_base, va)
        if off is None:
            print(f"  {p['name']:<40} va={va:#x} len={len(old)}  !! VA not mapped")
            bad += 1
            continue
        cur = disk[off:off + len(old)]
        if cur == old:
            state = 'OK'
        elif cur == new:
            state = 'already patched'
            already += 1
        else:
            state = 'MISMATCH (file has ' + cur.hex(' ') + ')'
            bad += 1
        print(f"  {p['name']:<40} va={va:#x} len={len(old)}  {state}")
    if bad:
        print(f'\n{bad} patch site(s) do not match the installed exe. Aborting.')
        return 2

    if write_disk:
        if already == len(patches):
            print('All patches already present on disk; nothing to do.')
            return 0
        buf = bytearray(disk)
        for p in patches:
            va = int(p['va'], 16)
            old = parse_bytes(p['old'])
            new = parse_bytes(p['new'])
            off = va_to_file_offset(disk, pe, img_base, va)
            if buf[off:off + len(old)] == old:
                buf[off:off + len(old)] = new
        bak = exe + '.bak'
        if not os.path.exists(bak):
            import shutil
            shutil.copy2(exe, bak)
            print(f'backup written to {bak}')
        with open(exe, 'wb') as f:
            f.write(buf)
        print('Patched the exe on disk. Launch the game normally from Steam.')
        return 0

    if dry or no_launch:
        return 0

    si = STARTUPINFOA()
    si.cb = ctypes.sizeof(si)
    pi = PROCESS_INFORMATION()
    cmdline = ctypes.create_string_buffer(
        (f'"{exe}"' + (' ' + extra_args if extra_args else '')).encode('mbcs'))
    if extra_args:
        print(f'launch args: {extra_args}')
    if not k32.CreateProcessA(exe.encode('mbcs'), cmdline, None, None, False,
                              CREATE_SUSPENDED, None, os.path.dirname(exe).encode('mbcs'),
                              ctypes.byref(si), ctypes.byref(pi)):
        raise OSError(ctypes.get_last_error(), 'CreateProcess failed')

    print(f'pid {pi.dwProcessId} suspended')
    applied = 0
    try:
        base, size = module_base(pi.dwProcessId, exe, pi.hProcess)
        print(f'module base {base:#x} size {size:#x} (delta {base - img_base:+#x})')
        for p in patches:
            va = int(p['va'], 16)
            old = parse_bytes(p['old'])
            new = parse_bytes(p['new'])
            addr = base + (va - img_base)
            buf = ctypes.create_string_buffer(len(old))
            n = ctypes.c_size_t()
            if not k32.ReadProcessMemory(pi.hProcess, ctypes.c_void_p(addr), buf, len(old), ctypes.byref(n)):
                raise OSError(ctypes.get_last_error(), f"ReadProcessMemory {p['name']}")
            cur = buf.raw[:n.value]
            if cur == new:
                applied += 1
                print(f"  = {p['name']} already patched at {addr:#x}")
                continue
            if cur != old:
                print(f"  ! {p['name']}: current bytes {cur.hex(' ')} != expected {old.hex(' ')} - SKIPPED")
                continue
            prot = wt.DWORD()
            if not k32.VirtualProtectEx(pi.hProcess, ctypes.c_void_p(addr), len(new), PAGE_EXECUTE_READWRITE, ctypes.byref(prot)):
                raise OSError(ctypes.get_last_error(), f"VirtualProtectEx {p['name']}")
            if not k32.WriteProcessMemory(pi.hProcess, ctypes.c_void_p(addr), new, len(new), ctypes.byref(n)):
                raise OSError(ctypes.get_last_error(), f"WriteProcessMemory {p['name']}")
            k32.VirtualProtectEx(pi.hProcess, ctypes.c_void_p(addr), len(new), prot.value, ctypes.byref(prot))
            applied += 1
            print(f"  + {p['name']} patched at {addr:#x}")
        k32.FlushInstructionCache(pi.hProcess, None, 0)
    finally:
        k32.ResumeThread(pi.hThread)
        k32.CloseHandle(pi.hThread)

    if smoke:
        time.sleep(smoke)
        code = wt.DWORD()
        alive = bool(k32.GetExitCodeProcess(pi.hProcess, ctypes.byref(code))) and code.value == 259
        print(f'smoke: applied={applied}/{len(patches)} alive_after_{smoke}s={alive}'
              + ('' if alive else f' exitcode={code.value:#x}'))
        if alive:
            k32.TerminateProcess(pi.hProcess, 0)
        k32.CloseHandle(pi.hProcess)
        return 0 if alive else 1

    k32.CloseHandle(pi.hProcess)
    print('resumed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
