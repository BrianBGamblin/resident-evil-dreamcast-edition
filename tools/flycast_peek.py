"""flycast_peek.py - look inside a running Flycast guest from Windows, without stopping it.

    python flycast_peek.py vars PID ELF sym[:words] ...   words at each symbol (or 0x8cXXXXXX)
    python flycast_peek.py threads PID ELF                every KOS thread: label, state, pc/pr,
                                                         and a rough backtrace from its stack

The guest's 16 MB of RAM is found in the emulator's address space by matching the ELF's first
loaded bytes (ReadProcessMemory), so it works whatever Flycast's log says the base is. Symbols
come from sh-elf-nm, places from sh-elf-addr2line. Use the ELF the running disc was built from.

Born 10/18 (RE1 sweeps ultB/ultD went silent mid-run): it showed the game running and the
script still visiting rooms - KOS had switched its serial line off - in minutes, where the
log had nothing to say. A thread's saved pc is where it last left the CPU: for the running
thread it is stale, and the stack scan is a guess (any .text address on the stack).
Layout: KOS 2.x kthread_t, irq_context 57 words (228 bytes) then t_list.
"""
import ctypes
import ctypes.wintypes as wt
import re
import struct
import subprocess
import sys

BIN = r"C:\DreamSDK\opt\toolchains\dc\sh-elf\bin"
k32 = ctypes.WinDLL("kernel32", use_last_error=True)


class MBI(ctypes.Structure):
    _fields_ = [("BaseAddress", ctypes.c_void_p), ("AllocationBase", ctypes.c_void_p), ("AllocationProtect", wt.DWORD),
                ("PartitionId", wt.WORD), ("RegionSize", ctypes.c_size_t), ("State", wt.DWORD), ("Protect", wt.DWORD),
                ("Type", wt.DWORD)]


class Guest:
    def __init__(self, pid, elf):
        self.elf = elf
        self.h = k32.OpenProcess(0x0410, False, pid)
        d = open(elf, "rb").read()
        phoff, = struct.unpack_from("<I", d, 28)
        phnum, = struct.unpack_from("<H", d, 44)
        for i in range(phnum):
            t, off, vaddr, _, filesz = struct.unpack_from("<IIIII", d, phoff + 32 * i)
            if t == 1 and filesz > 256:
                break
        sig, ram_off = d[off:off + 64], vaddr & 0x00FFFFFF
        self.base, addr, mbi = None, 0, MBI()
        while k32.VirtualQueryEx(self.h, ctypes.c_void_p(addr), ctypes.byref(mbi), ctypes.sizeof(mbi)):
            if mbi.State == 0x1000 and mbi.RegionSize >= ram_off + 64 and self._read(mbi.BaseAddress + ram_off, 64) == sig:
                self.base = mbi.BaseAddress
                break
            addr = (mbi.BaseAddress or 0) + mbi.RegionSize
            if addr >= 1 << 47:
                break
        if self.base is None:
            sys.exit("guest RAM not found (is this the ELF the running disc was built from?)")
        self.syms = {}
        for line in subprocess.run([BIN + r"\sh-elf-nm.exe", "-C", elf], capture_output=True, text=True).stdout.splitlines():
            p = line.split(" ", 2)
            if len(p) == 3:
                self.syms[p[2].replace("(anonymous namespace)::", "")] = int(p[0], 16)
        self.text_hi = self.syms.get("_etext", self.syms.get("__etext", 0x8c400000))

    def _read(self, addr, n):
        buf, got = ctypes.create_string_buffer(n), ctypes.c_size_t()
        if not k32.ReadProcessMemory(self.h, ctypes.c_void_p(addr), buf, n, ctypes.byref(got)):
            return None
        return buf.raw[:got.value]

    def read(self, gaddr, n):
        return self._read(self.base + (gaddr & 0x00FFFFFF), n)

    def sym(self, name):
        return int(name, 16) if name.startswith("0x") else self.syms.get(name, self.syms.get("_" + name))

    def where(self, addrs):
        if not addrs:
            return []
        out = subprocess.run([BIN + r"\sh-elf-addr2line.exe", "-f", "-C", "-s", "-e", self.elf] + ["%x" % a for a in addrs],
                             capture_output=True, text=True).stdout.splitlines()
        return ["%s %s" % (out[2 * i], out[2 * i + 1]) for i in range(len(addrs))]


def cmd_vars(g, specs):
    for spec in specs:
        name, _, cnt = spec.partition(":")
        a = g.sym(name)
        if a is None:
            print("%-28s ?" % name)
            continue
        n = int(cnt or 1)
        words = struct.unpack("<%dI" % n, g.read(a, 4 * n))
        print("%-28s %08x: %s" % (name, a, " ".join("%08x" % w for w in words)))


def cmd_threads(g):
    t = struct.unpack("<I", g.read(g.sym("thd_list"), 4))[0]
    for _ in range(64):
        if not t:
            break
        raw = g.read(t, 512)
        pc, pr = struct.unpack_from("<II", raw, 0)
        sp = struct.unpack_from("<I", raw, (8 + 32 + 15) * 4)[0]
        tid, prio, _, _, state, wobj = struct.unpack_from("<6I", raw, 252)
        m = re.search(rb"[ -~]{3,}\x00", raw[300:])
        print("== %-14s tid %d prio %d state %d (1 running 2 ready 3 waiting) wait_obj %08x" %
              (m.group(0)[:-1].decode() if m else "?", tid, prio, state, wobj))
        for line in g.where([pc, pr]):
            print("     ", line)
        stack = g.read(sp, 1024) if (sp >> 24) in (0x8c, 0x8d) else b""
        ret = [w for (w,) in struct.iter_unpack("<I", stack or b"") if 0x8c010000 <= w < g.text_hi and w & 1 == 0]
        for line in g.where(ret[:14]):
            print("        .. ", line)
        t = struct.unpack_from("<I", raw, 228)[0]


if __name__ == "__main__":
    if len(sys.argv) < 4 or sys.argv[1] not in ("vars", "threads"):
        sys.exit(__doc__)
    guest = Guest(int(sys.argv[2]), sys.argv[3])
    print("guest RAM at %x" % guest.base)
    cmd_vars(guest, sys.argv[4:]) if sys.argv[1] == "vars" else cmd_threads(guest)
