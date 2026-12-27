"""A modelled NAND chip behind the i.MX37's flash controller (NFC v3.1).

Only what the two users of it need: Samsung's own code (samsung.py) and our
reader (ours.py). The controller is a model made from Freescale's published
header, not a measurement of the real one.
"""
import copy

PAGE, SECT, SPARE_STEP = 4096, 8, 64
FF_MAIN, FF_SPARE = b"\xff" * PAGE, b"\xff" * (SPARE_STEP * SECT)

IDS = {"D514": (bytes([0xEC, 0xD5, 0x14, 0xB6, 0x74]), 4096),
       "D755": (bytes([0xEC, 0xD7, 0x55, 0xB6, 0x78]), 8192),
       "D7D5": (bytes([0xEC, 0xD7, 0xD5, 0x29, 0x38]), 8192)}


class PowerLoss(Exception):
    pass


class Nand:
    PPB = 128

    def __init__(self, idname="D514", chips=1):
        self.id, self.blocks = IDS[idname]
        self.chips = chips
        self.pages = {}         # (chip, page) -> (main, spare)
        self.errors = {}        # (chip, page) -> [bit errors per 512 bytes]
        self.bad = set()        # (chip, block): erase fails, and program too
        self.worn = set()       # (chip, block): only erase fails
        self.cut_after = None   # programs left until the power goes
        self.cut_erase = False  # an erase also counts for cut_after
        self.counts = {}
        self.unknown = []

    def clone(self):
        return copy.deepcopy(self)

    def count(self, name):
        self.counts[name] = self.counts.get(name, 0) + 1

    def tick(self):
        if self.cut_after is not None:
            if self.cut_after == 0:
                raise PowerLoss()
            self.cut_after -= 1


class Controller:
    """The registers. `ram` reads and writes the memory of the emulator."""

    def __init__(self, nand, read, write, axi, ip, locked_reads=lambda v: v):
        self.n, self.rd, self.wr = nand, read, write
        self.axi, self.ip = axi, ip
        self.readback = locked_reads    # what WRPROT reads back as
        self.cmd = None
        self.addr = []
        self.status = {}        # (chip, die): of its last program or erase
        self.asked = 0x70
        self.wrprot_log = []
        self.shown = 0xDB6      # three bits a chip: 6 not locked, 2 locked
        self.reg_log = {}
        self.latch = None
        self.busy_reads = 0

    def r32(self, a):
        return int.from_bytes(self.rd(a, 4), "little")

    def w32(self, a, v):
        self.wr(a, (v & 0xFFFFFFFF).to_bytes(4, "little"))

    def page(self):
        a = self.addr
        return a[2] | a[3] << 8 | a[4] << 16

    def on_write(self, a, v):
        """Before the store. Returns a value to store instead, or None."""
        off = a - self.axi
        self.reg_log.setdefault(a, set()).add(v)
        if off == 0x1E0C:
            self.launch(v)
        elif a == self.ip:
            self.wrprot_log.append(v)
            self.wrprot = v
            at = 3 * (v >> 20 & 3)
            if v & 7 in (2, 4):
                self.shown = self.shown & ~(7 << at) | (v & 7 | 2) << at
                if v & 7 == 2:
                    self.shown &= ~(4 << at)
            return self.readback(v & ~0x7FF8 | self.shown << 3)
        return None

    def launch(self, op):
        n, chip = self.n, (self.r32(self.axi + 0x1E04) >> 8) & 7
        val = self.r32(self.axi + 0x1E00)
        if op == 1:
            self.command(val & 0xFF, chip)
        elif op == 2:
            self.addr.append((val >> 16) & 0xFF)
        elif op == 4:
            self.latch = (bytes(self.rd(self.axi, PAGE)),
                          bytes(self.rd(self.axi + PAGE, SPARE_STEP * SECT)))
        elif op == 8:
            self.output(chip)
        elif op == 0x10:
            self.wr(self.axi, (n.id if chip < n.chips else bytes(5))
                    .ljust(16, b"\0"))
        elif op == 0x20:
            dies = {0x70: (0, 1), 0xF1: (0,), 0xF2: (1,)}[self.asked]
            v = 0
            for d in dies:
                v |= self.status.get((chip, d), 0x40)
            self.wr(self.axi, bytes([v, 0, 0, 0]))
        else:
            n.unknown.append(("launch", op))
        self.w32(self.ip + 0x18, self.r32(self.ip + 0x18) | 0x80000000)

    @staticmethod
    def result(failed, blk):
        """Ready; bit 0: failed, bit 1 or 2: in plane 0 or 1."""
        return 0x41 | 2 << (blk & 1) if failed else 0x40

    def command(self, c, chip):
        n = self.n
        n.count("%02x" % c)
        if c in (0x00, 0x60, 0x80, 0x90):
            self.cmd, self.addr = c, []
        elif c in (0x70, 0xF1, 0xF2):       # F1, F2: status of one die
            self.asked = c
        elif c in (0x30, 0xFF):
            pass
        elif c == 0xD0:
            a = self.addr
            blk = (a[0] | a[1] << 8 | a[2] << 16) // n.PPB
            assert self.wrprot & 7 == 4, "erase while locked"
            n.tick()
            failed = (chip, blk) in n.bad | n.worn
            self.status[chip, blk // 4096] = self.result(failed, blk)
            if not failed:
                for p in range(blk * n.PPB, (blk + 1) * n.PPB):
                    n.pages.pop((chip, p), None)
                    n.errors.pop((chip, p), None)
        elif c == 0x10:
            p = self.page()
            assert self.wrprot & 7 == 4, "program while locked"
            assert (chip, p) not in n.pages or (chip, p // n.PPB) in n.bad | n.worn, \
                "program twice %x" % p
            if n.cut_after == 0:            # half programmed page
                n.pages[chip, p] = self.latch
                n.errors[chip, p] = [15] * SECT
            n.tick()
            failed = (chip, p // n.PPB) in n.bad
            self.status[chip, p // n.PPB // 4096] = \
                self.result(failed, p // n.PPB)
            if not failed:
                n.pages[chip, p] = self.latch
        else:
            n.unknown.append(("command", c))

    def output(self, chip):
        n, p = self.n, self.page()
        key = (chip, p)
        main, spare = n.pages.get(key, (FF_MAIN, FF_SPARE))
        if chip >= n.chips or p >= n.blocks * n.PPB:
            main, spare = bytes(PAGE), bytes(len(FF_SPARE))
        err = n.errors.get(key, [0] * SECT)
        if any(e > 8 for e in err):         # not repaired: visibly wrong data
            m, s = bytearray(main), bytearray(spare)
            for i, e in enumerate(err):
                if e > 8:
                    for k in range(i * 512, i * 512 + 512, 7):
                        m[k] ^= 0x5A
                    for k in range(i * 64, i * 64 + 26):
                        s[k] ^= 0x5A
            main, spare = bytes(m), bytes(s)
        self.wr(self.axi, main)
        self.wr(self.axi + PAGE, spare)
        self.w32(self.axi + 0x1E08,
                 sum(min(e, 15) << 4 * i for i, e in enumerate(err)))
        n.count("page reads")
