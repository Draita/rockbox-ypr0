"""Runs our own drivers, built for the player by build.sh, on the same chip."""
import os
from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_MEM_WRITE, \
    UC_HOOK_MEM_UNMAPPED, UC_HOOK_MEM_READ
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, \
    UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_CPU_ARM_1176
from nandmodel import Controller

RAM, DATA, STACK, STOP = 0x40000000, 0x41000000, 0x42000000, 0x42000100
AXI, IP = 0x7FFF0000, 0x7FFF2000
READ_COMMANDS = {"00", "30", "70", "90", "page reads"}


class Ours:
    def __init__(self, nand, config2=0x006D110A, readback=lambda v: v):
        self.nand = nand
        nand.counts, nand.unknown = {}, []
        u = self.u = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        u.ctl_set_cpu_model(UC_CPU_ARM_1176)
        for a, n in ((RAM, 0x1000000), (DATA, 0x800000),
                     (STACK - 0x10000, 0x11000), (AXI, 0x3000)):
            u.mem_map(a, n)
        with open(os.environ["OURS_ELF"], "rb") as fh:
            f = ELFFile(fh)
            for s in f.iter_segments():
                if s["p_type"] == "PT_LOAD":
                    u.mem_write(s["p_vaddr"], s.data())
            self.sym = {s.name: s["st_value"] for s in
                        f.get_section_by_name(".symtab").iter_symbols()}
        self.c = Controller(nand, u.mem_read, u.mem_write, AXI, IP, readback)
        self.c.w32(IP, 0x00020004)          # as MBoot leaves it: unlocked
        self.c.w32(IP + 4, 0x1FFF0000)
        self.c.w32(IP + 0x14, config2)
        self.dead = False                   # controller never gets done
        self.fix = None
        self.ip_writes, self.boom = {}, None
        u.hook_add(UC_HOOK_MEM_WRITE, self.on_write, None, AXI, IP + 0xFFF)
        u.hook_add(UC_HOOK_MEM_READ, self.on_read, None, IP, IP + 3)
        u.hook_add(UC_HOOK_MEM_UNMAPPED, self.on_fault)

    def on_write(self, u, access, a, size, v, _):
        v &= 0xFFFFFFFF
        try:
            assert self.c.r32(self.sym["shim_open"]) == 1, "while closed"
            if AXI <= a < AXI + 0x1E00:
                if (a, v) != (AXI, 0):
                    raise AssertionError("write into the page buffer")
                return
            if a in (IP + 0x14, IP + 0x18):
                self.ip_writes.setdefault(a, set()).add(v)
                return
            if a not in (IP, AXI + 0x1E00, AXI + 0x1E04, AXI + 0x1E0C):
                raise AssertionError("write to %x" % a)
            if a == AXI + 0x1E0C and self.dead:
                return
            self.fix = self.c.on_write(a, v)
        except BaseException as e:
            self.boom = e
            u.emu_stop()

    def on_read(self, u, access, a, size, v, _):
        if self.fix is not None:            # what the register shows
            self.c.w32(IP, self.fix)

    def on_fault(self, u, access, a, size, v, _):
        self.boom = AssertionError("fault at %x, pc %x" %
                                   (a, u.reg_read(UC_ARM_REG_PC)))
        return False

    def poke(self, name, v):
        self.c.w32(self.sym[name], v)

    def call(self, name, *args):
        u = self.u
        for x, v in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2), args):
            u.reg_write(x, v)
        u.reg_write(UC_ARM_REG_SP, STACK)
        u.reg_write(UC_ARM_REG_LR, STOP)
        self.boom = None
        u.emu_start(self.sym[name], STOP)
        if self.boom:
            raise self.boom
        return u.reg_read(UC_ARM_REG_R0)

    def open(self, ticks=2000):
        """None, or why not."""
        if self.call("flash_ypr0n_open", ticks) & 0xFF:
            return None
        s = bytes(self.u.mem_read(self.c.r32(self.sym["shim_why"]), 80))
        return s[:s.index(0)].decode()

    def _read(self, name, sector, count):
        self.u.mem_write(DATA, b"\xDD" * (count * 512 + 16))
        r = self.call(name, sector, count, DATA)
        got = bytes(self.u.mem_read(DATA, count * 512 + 16))
        assert got[-16:] == b"\xDD" * 16, "wrote past the buffer"
        return None if r else got[:-16]

    def read(self, sector, count):
        """From all partitions, as Samsung's FTL_Read."""
        return self._read("ftl_read", sector, count)

    def read_drive(self, sector, count):
        return self._read("flash_ypr0n_read", sector, count)

    def check_harmless(self):
        """No command but those for reading, and always locked."""
        assert set(self.nand.counts) <= READ_COMMANDS, self.nand.counts
        assert not self.nand.unknown, self.nand.unknown
        for v in self.c.wrprot_log:
            assert v & 7 == 2 and v & 0xFF8CFFF8 == 0, hex(v)
        assert self.c.r32(IP + 4) == 0x1FFF0000
        return sum(self.nand.counts.get(c, 0) for c in
                   ("60", "d0", "80", "10", "15", "85", "f1", "f2"))
