"""Runs the player's own wmr.ko in an emulator on a modelled chip.

wmr.ko is Samsung's and is not in this repository: give its path in WMR_KO.
"""
import os
from elftools.elf.elffile import ELFFile
from elftools.elf.relocation import RelocationSection
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE, \
    UC_HOOK_MEM_WRITE, UC_HOOK_MEM_UNMAPPED
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, \
    UC_ARM_REG_R3, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC, \
    UC_CPU_ARM_1176
from nandmodel import Controller

BASE, STUB, PARAM = 0x10000000, 0x11000000, 0x12000000
HEAP, STACK, STOP = 0x13000000, 0x14100000, 0x11000FF0
AXI, IP = 0xF9000000, 0xFC2DB000
ARGS = (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3)


class Refused(Exception):
    pass


class Samsung:
    def __init__(self, nand, verbose=False):
        self.nand, self.verbose, self.log = nand, verbose, []
        u = self.u = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        u.ctl_set_cpu_model(UC_CPU_ARM_1176)
        for a, n in ((BASE, 0x100000), (STUB, 0x1000), (PARAM, 0x40000),
                     (HEAP, 0x1000000), (STACK - 0x100000, 0x101000),
                     (AXI, 0x2000), (IP, 0x1000), (0xFC088000, 0x5000),
                     (0xFC084000, 0x1000), (0xFC28C000, 0x1000),
                     (0xC3F84000, 0x1000), (0xC3F88000, 0x1000),
                     (0xC3F8C000, 0x1000), (0xC3FA8000, 0x1000)):
            u.mem_map(a, n)
        for a in (0xFC088000, 0xFC08C000, 0xFC084000):
            u.mem_write(a, b"\xff" * 4)     # ready/busy pins: ready
        self.load(os.environ["WMR_KO"])
        self.c = Controller(nand, u.mem_read, u.mem_write, AXI, IP)
        u.hook_add(UC_HOOK_MEM_WRITE, self.on_write, None, AXI + 0x1E00,
                   AXI + 0x1E0F)
        u.hook_add(UC_HOOK_MEM_WRITE, self.on_write, None, IP, IP + 3)
        u.hook_add(UC_HOOK_CODE, self.on_stub, None, STUB, STUB + 0xFFF)
        u.hook_add(UC_HOOK_MEM_UNMAPPED, self.on_fault)
        self.boom = None

    def load(self, path):
        with open(path, "rb") as fh:
            f = ELFFile(fh)
            at, pos = {}, BASE
            for i, s in enumerate(f.iter_sections()):
                if s["sh_flags"] & 2:
                    pos = (pos + 63) & ~63
                    at[i] = pos
                    if s["sh_type"] != "SHT_NOBITS":
                        self.u.mem_write(pos, s.data())
                    pos += s["sh_size"]
            tab = f.get_section_by_name(".symtab")
            self.stubs, self.sym, val = {}, {}, []
            for s in tab.iter_symbols():
                x = s["st_shndx"]
                if x == "SHN_UNDEF" and s.name:
                    a = STUB + 16 * len(self.stubs)
                    self.stubs[a] = s.name
                    # data: semaphores, high_memory, caches
                    self.u.mem_write(a, b"\x01\0\0\0" + bytes(12)
                                     if s.name in ("bml_sem", "high_memory",
                                                   "bml_debug_sema")
                                     else bytes.fromhex("1eff2fe1"))
                elif isinstance(x, int):
                    a = at.get(x, 0) + s["st_value"]
                    if s.name:
                        self.sym[s.name] = a
                else:
                    a = s["st_value"]
                val.append(a)
            for r in f.iter_sections():
                if not isinstance(r, RelocationSection) or \
                        r["sh_info"] not in at:
                    continue
                for e in r.iter_relocations():
                    p = at[r["sh_info"]] + e["r_offset"]
                    w = int.from_bytes(self.u.mem_read(p, 4), "little")
                    v, t = val[e["r_info_sym"]], e["r_info_type"]
                    if t == 2:
                        w += v
                    elif t in (1, 28, 29):
                        d = (w & 0xFFFFFF) << 2
                        d -= (d & 0x2000000) << 1
                        w = w & 0xFF000000 | (d + v - p) >> 2 & 0xFFFFFF
                    else:
                        raise ValueError(t)
                    self.u.mem_write(p, (w & 0xFFFFFFFF).to_bytes(4, "little"))

    def on_write(self, u, access, a, size, v, _):
        try:
            v &= 0xFFFFFFFF
            self.c.on_write(a, v)
        except BaseException as e:
            self.boom = e
            u.emu_stop()

    def on_fault(self, u, access, a, size, v, _):
        self.boom = Refused("fault at %x, pc %x" %
                            (a, u.reg_read(UC_ARM_REG_PC)))
        return False

    def cstr(self, a):
        s = bytes(self.u.mem_read(a, 200))
        return s[:s.index(0)].decode("latin1")

    def on_stub(self, u, a, size, _):
        if a == STOP:
            u.emu_stop()
            return
        name = self.stubs.get(a, "?%x" % a)
        r = [u.reg_read(x) for x in ARGS]
        ret = 0
        if name == "printk":
            try:
                t = self.cstr(r[0]).replace("%x", "%08x").replace("%p", "%x")
                n = t.replace("%%", "").count("%")
                t = t.replace("%s", "%x") % tuple(r[1:1 + n]) if n < 4 else t
            except Exception:
                t = "?"
            self.log.append(t.strip())
            if self.verbose:
                print("   ", t.strip())
            if "Assert" in t:
                self.boom = Refused("assert: " + self.log[-1])
                u.emu_stop()
        elif name == "KernelParamGet":
            ret = PARAM
        elif name == "memcpy":
            u.mem_write(r[0], bytes(u.mem_read(r[1], r[2])))
            ret = r[0]
        elif name == "memset":
            u.mem_write(r[0], bytes([r[1] & 0xFF]) * r[2])
            ret = r[0]
        elif name == "__memzero":
            u.mem_write(r[0], bytes(r[1]))
        elif name in ("__aeabi_uidiv", "__aeabi_uidivmod"):
            ret, rem = divmod(r[0], r[1])
            if name.endswith("mod"):
                u.reg_write(UC_ARM_REG_R1, rem)
        elif name not in ("init_waitqueue_head", "__up_wakeup"):
            self.boom = Refused("import " + name)
            u.emu_stop()
        u.reg_write(UC_ARM_REG_R0, ret)

    def call(self, name, *args):
        u = self.u
        for x, v in zip(ARGS, args):
            u.reg_write(x, v)
        u.reg_write(UC_ARM_REG_SP, STACK)
        u.reg_write(UC_ARM_REG_LR, STOP)
        self.boom = None
        u.emu_start(self.sym[name], STOP)
        if self.boom:
            raise self.boom
        return u.reg_read(UC_ARM_REG_R0)

    def must(self, name, *args):
        r = self.call(name, *args)
        if r:
            raise Refused("%s = %x: %s" % (name, r, self.log[-3:]))

    # What the player does at a start: MBoot opens, Linux takes that over.
    def start(self):
        self.must("WMR_Init", HEAP)
        self.must("VFL_Open")
        self.must("FTL_Open", HEAP)
        self.total = int.from_bytes(self.u.mem_read(HEAP, 4), "little")
        return self

    def write(self, sector, data):
        self.u.mem_write(HEAP + 0x1000, data)
        self.must("FTL_Write", sector, len(data) // 512, HEAP + 0x1000)

    def read(self, sector, count):
        """Data, or None if Samsung's code reports an error."""
        self.u.mem_write(HEAP + 0x1000, b"\xEE" * (count * 512))
        if self.call("FTL_Read", sector, count, HEAP + 0x1000):
            return None
        return bytes(self.u.mem_read(HEAP + 0x1000, count * 512))

    def sync(self):
        self.must("VFL_Sync")

    def param(self, off):
        """A word of the geometry Samsung's code worked out."""
        g = int.from_bytes(self.u.mem_read(self.sym["gpKernelParam"], 4),
                           "little")
        return int.from_bytes(self.u.mem_read(g + off, 4), "little")
