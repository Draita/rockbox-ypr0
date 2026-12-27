"""Our flash reader against Samsung's own code, on modelled chips.

usage: WMR_KO=wmr.ko OURS_ELF=ours.elf test_flash.py [-j N] [part ...]
Needs unicorn and pyelftools. Nothing here touches a real player.
"""
import random
import struct
import sys
import time
from concurrent.futures import ProcessPoolExecutor

from nandmodel import Nand, PowerLoss
from ours import Ours
from samsung import Refused, Samsung


class Fail(Exception):
    pass


def check(ok, what):
    if not ok:
        raise Fail(what)


class Player:
    """Samsung's code on a chip, and what was written with it."""

    def __init__(self, seed, idname="D514", chips=1, nand=None):
        self.rnd = random.Random(seed)
        self.nand = nand or Nand(idname, chips)
        self.s = Samsung(self.nand).start()
        self.span = self.s.param(36)            # sectors per virtual block
        self.truth, self.hot = {}, None
        self.maybe = {}                         # being written at a power cut

    def write(self, sector, count):
        d = self.rnd.randbytes(count * 512)
        self.maybe = {sector + i: d[i * 512:i * 512 + 512]
                      for i in range(count)}
        self.s.write(sector, d)
        self.truth.update(self.maybe)
        self.maybe = {}

    def work(self, times, blocks=16):
        r, span = self.rnd, self.span
        if not self.hot:
            self.hot = [r.randrange(self.s.param(56)) for _ in range(blocks)]
        for _ in range(times):
            at, kind = r.choice(self.hot) * span, r.random()
            if kind < .1:
                self.write(at + r.randrange(span // 2),
                           r.randrange(100, min(2000, span // 2)))
            elif kind < .4:
                self.write(at + r.randrange(64) * 8, 8 * r.randrange(1, 9))
            else:
                self.write(at + r.randrange(span - 40), r.randrange(1, 40))

    def restart(self):
        self.s = Samsung(self.nand).start()


def compare(p, o, samples=60):
    """Every sector that was written, and others: ours == Samsung's == truth"""
    total = int(o.call("ftl_sectors"))
    check(total == p.s.total, "size %d, not %d" % (total, p.s.total))
    ranges, done = [], sorted(p.truth)
    i = 0
    while i < len(done):
        j = i
        while j + 1 < len(done) and done[j + 1] == done[j] + 1 and j - i < 1000:
            j += 1
        ranges.append((max(done[i] - 3, 0), j - i + 7))
        i = j + 1
    for _ in range(samples):
        n = p.rnd.randrange(1, 300)
        ranges.append((p.rnd.randrange(total - n), n))
    ranges.append((total - 5, 5))
    sectors = 0
    for at, n in ranges:
        n = min(n, total - at)
        a, b = p.s.read(at, n), o.read(at, n)
        check(a is not None, "Samsung's own read fails at %d" % at)
        check(a == b, "differs at %d+%d%s" % (at, n, "" if b else " (error)"))
        for k in range(n):
            t = p.truth.get(at + k)
            check(t is None or t == b[k * 512:k * 512 + 512], "not what was "
                  "written: %d" % (at + k))
        sectors += n
    return sectors


def opened(nand, **kw):
    o = Ours(nand.clone(), **kw)
    why = o.open()
    check(o.check_harmless() == 0, "program or erase")
    return o, why


def finish(o):
    check(o.check_harmless() == 0, "program or erase")


def clean(seed, idname, chips, times):
    p = Player(seed, idname, chips)
    p.work(times)
    p.s.sync()
    out = []
    for again in (False, True):
        if again:
            p.restart()
        o, why = opened(p.nand)
        check(not why, why)
        ticks = o.c.r32(o.sym["current_tick"])
        out.append(compare(p, o))
        finish(o)
    return "%d + %d sectors the same, open in %d0 ms" % (*out, ticks)


def unclean(seed, idname, chips, cuts):
    """Power cut in the middle of a write. Ours may refuse, or must read what
    Samsung's code reads after it has opened, and tidied up, the same chip."""
    p = Player(seed, idname, chips)
    p.work(60)
    refused, same, why_all, lost = 0, 0, {}, 0
    for _ in range(cuts):
        p.nand.cut_after = p.rnd.randrange(1, 150)
        try:
            p.work(1000)
        except PowerLoss:
            pass
        p.nand.cut_after = None
        o, why = opened(p.nand)
        try:
            p.restart()
        except (Refused, PowerLoss) as e:
            lost += 1
            check(why, "opened what Samsung's code refuses: %s" % e)
            return "Samsung's own code refuses it: %s" % e
        # Half of the last write may have arrived: Samsung's code decides
        for x, new in p.maybe.items():
            got = p.s.read(x, 1)
            old = p.truth.get(x)
            check(got == new or old is None or got == old, "lost %d" % x)
            p.truth[x] = got
        p.maybe = {}
        if why:
            refused += 1
            why_all[why] = why_all.get(why, 0) + 1
        else:
            compare(p, o, 5)
            finish(o)
            same += 1
        o, why = opened(p.nand)         # as on the player: MBoot went first
        check(not why, "after Samsung's repair: %s" % why)
        compare(p, o, 5)
        finish(o)
    return "%d cuts: %d the same, %d refused %s; after Samsung's repair all " \
        "the same" % (cuts, same, refused, why_all)


def bad_blocks(seed, idname, chips):
    nand, rnd = Nand(idname, chips), random.Random(seed)
    factory = set()
    for _ in range(25):                         # marked by the factory
        c, b = rnd.randrange(chips), rnd.randrange(6, nand.blocks)
        factory.add((c, b))
        nand.pages[c, b * 128 + 127] = (b"\xff" * 4096, b"\0" + b"\xff" * 511)
    nand.bad |= factory
    p = Player(seed, nand=nand)
    p.work(40)
    for _ in range(12):                         # and some that wear out
        used = [(c, pg // 128) for c, pg in nand.pages if pg // 128 % 4096 > 5]
        nand.worn.add(rnd.choice(used))
        p.work(25)
    p.s.sync()
    o, why = opened(p.nand)
    check(not why, why)
    n = compare(p, o)
    table = sum(1 for i in range(154) for b in range(p.s.param(96)) if 0 <
                struct.unpack_from("<H", nand.pages.get(
                    newest_table(nand, b), (bytes(4096),))[0], 152 + 2 * i)[0]
                < 0xffff)
    check(table >= len(factory), "too few stand-ins: %d" % table)
    p.restart()
    o, why = opened(p.nand)
    check(not why, why)
    compare(p, o)
    finish(o)
    return "%d stand-ins in use, %d sectors the same" % (table, n)


def newest_table(nand, bank):
    per = 2 if nand.blocks == 8192 else 1
    best = None
    for b in range(1, 5):
        k = (bank // per, bank % per * 4096 * 128 + b * 128)
        if k in nand.pages:
            age = struct.unpack_from("<I", nand.pages[k][1], 64)[0]
            if nand.pages[k][1][128] == 0 and (best is None or age < best[0]):
                best = age, k
    return best[1]


def bit_errors(seed, idname, chips):
    p = Player(seed, idname, chips)
    p.work(60)
    p.s.sync()
    n, rnd = p.nand, p.rnd
    for k in n.pages:
        n.errors[k] = [rnd.randrange(9) for _ in range(8)]
    o, why = opened(n)
    check(not why, why)
    compare(p, o, 5)

    # Beyond repair, one sector at a time, in pages of the drive
    n.errors.clear()
    first = p.s.param(128) * 128
    pages = [k for k in n.pages if k[1] % (4096 * 128) >= first and
             n.pages[k][1][131] == 0x0F and n.pages[k][1][195] in (0, 0x0F)]
    lost = refused = 0
    known = sorted(p.truth)
    copies = {}
    for m, _ in n.pages.values():
        for i in range(0, 4096, 512):
            copies[m[i:i + 512]] = copies.get(m[i:i + 512], 0) + 1
    pages = [k for k in pages if n.pages[k][0][:4] != b"\xff" * 4 and
             all(copies[n.pages[k][0][i:i + 512]] == 1
                 for i in range(0, 4096, 512))]     # not an old version
    for k in rnd.sample(pages, min(40, len(pages))):
        bad = rnd.randrange(8)
        n.errors = {k: [0] * bad + [15] + [0] * (7 - bad)}
        o, why = opened(n)
        if why:
            check(why == "log: unreadable page" and bad in (1, 2, 3), why)
            refused += 1
            continue
        data = n.pages[k][0][bad * 512:bad * 512 + 512]
        for x in known:
            if p.truth[x] == data:
                check(o.read(x, 1) is None, "a damaged sector was given")
                check(o.read(x ^ 1, 1) == p.truth.get(x ^ 1, o.read(x ^ 1, 1)),
                      "its neighbour")
                lost += 1
                break
        finish(o)
    check(lost > 3, "no damaged sector was in use")
    return "repairable: the same; beyond repair: %d reported as an error, %d " \
        "refused" % (lost, refused)


def tables_unreadable(seed, idname, chips):
    """Each page that the state is made from, unreadable: must refuse."""
    p = Player(seed, idname, chips)
    p.work(50)
    p.s.sync()
    n = p.nand
    base = Ours(n.clone())
    check(base.open() is None, "open")
    seen = {}
    tables = [(0, 126), (0, 127), newest_table(n, 0)]
    m = [k for k in n.pages if k[1] % (4096 * 128) >= p.s.param(128) * 128 and
         n.pages[k][1][128] == 0 and n.pages[k][1][129] == 0xFF]
    ages = sorted((struct.unpack_from("<I", n.pages[k][1], 64)[0], k)
                  for k in m)
    tables.append(ages[0][1])                   # the newest map page
    for k in tables:
        n.errors = {k: [0, 15, 0, 0, 0, 0, 0, 0]}
        _, why = opened(n)
        check(why, "opened without page %s" % (k,))
        seen[why] = seen.get(why, 0) + 1
    return "refused: %s" % seen


def tables_wrong(seed, idname, chips, times):
    """Wrong bytes that error correction can't see. Refuse, or be right. Not in
    the one field that nothing else on the flash confirms: the logical block of
    a log."""
    p = Player(seed, idname, chips)
    p.work(50)
    p.s.sync()
    n, rnd = p.nand, p.rnd
    first = p.s.param(128) * 128
    maps = [k for k in n.pages if k[1] % 524288 >= first and n.pages[k][1][128] == 0 and n.pages[k][1][129] == 0xFF]
    maps.sort(key=lambda k: struct.unpack_from("<I", n.pages[k][1], 64)[0])
    places = [(newest_table(n, b), 0, 2008) for b in range(p.s.param(96))] + \
        [(maps[0], 0, 1024)] * 3 + [(k, 512, 512 + 400) for k in maps[1:4]]
    known = sorted(p.truth)
    right = wrong = 0
    reasons = {}
    for _ in range(times):
        k, a, b = rnd.choice(places)
        keep = n.pages[k]
        m = bytearray(keep[0])
        for _ in range(rnd.choice((1, 1, 2, 16))):
            x = rnd.randrange(a, b)
            if not (k[1] % 524288 >= first and 136 <= x < 160):
                m[x] = rnd.randrange(256)
        n.pages[k] = bytes(m), keep[1]
        o, why = opened(n)
        n.pages[k] = keep
        if why:
            reasons[why] = reasons.get(why, 0) + 1
            continue
        good = all(o.read(x, 1) == p.truth[x] for x in rnd.sample(known, 150))
        right += good
        wrong += not good
    check(wrong == 0, "%d of %d gave wrong data" % (wrong, times))
    return "%d refused, %d harmless and right; %s" % \
        (sum(reasons.values()), right, reasons)


def empty():
    out = []
    for nand in (Nand(), Nand("D755", 2)):
        o, why = opened(nand)
        check(why, "opened an empty flash")
        check(o.read_drive(0, 1) is None, "read from it")
        out.append(why)
    return "refused: %s" % out


def controller():
    p = Player(1)
    p.work(5)
    n = p.nand
    seen = []

    def refuses(what, o):
        why = o.open()
        check(why, "opened with " + what)
        check(o.read_drive(0, 1) is None, "read with " + what)
        check(o.nand.counts.get("page reads", 0) == 0 or what == "stuck pin",
              "read a page with " + what)
        o.check_harmless()
        seen.append("%s: %s" % (what, why))

    refuses("other settings", Ours(n.clone(), config2=0x006D1109))
    # The lock bit doesn't show, or shows as unlocked: not one command
    for name, back in (("register reads 0", lambda v: 0),
                       ("still unlocked", lambda v: v & ~7 | 4),
                       ("lock-tight", lambda v: v | 1),
                       ("other chip", lambda v: v ^ 0x100000),
                       ("shown as not locked", lambda v: v | 4 << 3)):
        o = Ours(n.clone(), readback=back)
        refuses(name, o)
        check(not o.nand.counts, "a command with " + name)
    # The second chip doesn't show as locked: no page is read
    refuses("second chip not locked",
            Ours(Nand("D7D5", 2), readback=lambda v: v | 4 << 6))
    o = Ours(n.clone())
    o.dead = True
    refuses("no answer", o)
    o = Ours(n.clone())
    o.poke("shim_clock", 0)
    refuses("clock off", o)
    o = Ours(n.clone())
    o.poke("shim_ready", 0)
    refuses("stuck pin", o)
    other = n.clone()
    other.id = bytes([0xEC, 0xDC, 0x10, 0, 0])
    refuses("unknown chip", Ours(other))
    other = n.clone()
    other.id = bytes([0x98, 0xD5, 0x14, 0, 0])
    refuses("other maker", Ours(other))

    # MBoot's last read was one without error correction
    o = Ours(n.clone(), config2=0x006D1102)
    check(o.open() is None, "ECC was off")
    check(o.c.r32(0x7FFF2014) == 0x006D110A, "ECC stayed off")
    check(o.ip_writes[0x7FFF2014] == {0x006D110A}, "wrote something else")
    compare(p, o, 5)
    # The protection goes off while it is in use: no more reads
    o.c.readback = lambda v: v & ~7 | 4
    before = dict(o.nand.counts)
    check(o.read(0, 8) is None, "read while unlocked")
    check(o.nand.counts == before, "command while unlocked")

    # A "done" that is left over is not an answer
    o = Ours(n.clone())
    o.c.w32(0x7FFF2018, 0x80000000)
    o.dead = True
    refuses("old done bit", o)
    # After one time-out nothing at all until it is opened again
    for how in ("dead", "pin"):
        o = Ours(n.clone())
        check(o.open() is None, "good chip")
        stuck = [(o.poke, "shim_ready")] if how == "pin" else []
        o.dead = how == "dead"
        for poke, name in stuck:
            poke(name, 0)
        check(o.read(0, 8) is None, "read from a stuck chip")
        o.dead = False
        for poke, name in stuck:
            poke(name, 1)
        before, regs = dict(o.nand.counts), len(o.c.wrprot_log)
        check(o.read(0, 8) is None and o.read(800, 1) is None,
              "went on after a time-out")
        check((before, regs) == (o.nand.counts, len(o.c.wrprot_log)),
              "touched the controller after a time-out")
        o.call("flash_ypr0n_close")
        check(o.open() is None, "opens again")
        compare(p, o, 5)
        finish(o)
    # A chip that is too slow must not keep the card's drive waiting
    o = Ours(n.clone())
    o.poke("shim_page_us", 20000)
    why = o.open(500)
    check(why == "too slow", why)
    check(o.c.r32(o.sym["current_tick"]) < 520, "waited too long")
    return "; ".join(seen)


def blank():
    """Pages without data where there was some"""
    p = Player(5)
    p.work(60)
    p.s.sync()
    where = {}
    for k, (m, _) in p.nand.pages.items():
        for i in range(0, 4096, 512):
            where.setdefault(m[i:i + 512], []).append(k)
    o, why = opened(p.nand)
    check(not why, why)
    logs = blocks = 0
    done = set()
    for x, d in p.truth.items():
        if len(where[d]) != 1 or where[d][0] in done or len(done) > 60:
            continue
        k = where[d][0]
        done.add(k)
        keep = o.nand.pages.pop(k)
        got = o.read(x, 1)
        o.nand.pages[k] = keep
        n = p.nand.clone()
        del n.pages[k]
        if got is None:
            logs += 1               # seen when it was opened, gone now
        else:
            theirs = Samsung(n).start().read(x, 1)
            check(got == theirs == b"\xff" * 512, "a blank page at %d" % x)
            blocks += 1
    finish(o)
    check(logs and blocks, "%d and %d" % (logs, blocks))
    return "%d in a log: error; %d in a block: ff, as Samsung's" % (logs, blocks)


def drive():
    p = Player(3, "D755", 2)
    last = p.s.total - 133120
    p.write(last - 8, 8 + 8)                    # the end, and into stl1
    p.write(0, 64)
    p.s.sync()
    o, why = opened(p.nand)
    check(not why, why)
    check(o.call("flash_ypr0n_sectors") == last, "size")
    check(o.read_drive(0, 64) == p.s.read(0, 64), "start")
    check(o.read_drive(last - 8, 8) == p.s.read(last - 8, 8), "end")
    for at, n in ((last - 7, 8), (last, 1), (last, 8), (0xFFFFFFFF, 1),
                  (0xFFFFFFF8, 16), (0, -1 & 0xFFFFFFFF)):
        check(o.call("flash_ypr0n_read", at, n, 0x41000000) != 0,
              "read %x+%x" % (at, n))
    check(o.call("flash_ypr0n_write", 0, 1, 0x41000000) != 0, "wrote")
    o.call("flash_ypr0n_close")
    check(o.read_drive(0, 1) is None, "read after closing")
    check(o.open() is None and o.read_drive(0, 64) == p.s.read(0, 64), "again")
    finish(o)
    return "%d MB, other partitions out of reach" % (last // 2048)


PARTS = {
    "clean-2GB": (clean, 1, "D514", 1, 260),
    "clean-4GB": (clean, 2, "D7D5", 1, 160),
    "clean-8GB": (clean, 3, "D755", 2, 110),
    "clean-16GB": (clean, 4, "D755", 4, 45),
    "clean-2x2GB": (clean, 5, "D514", 2, 160),
    "unclean-2GB": (unclean, 6, "D514", 1, 25),
    "unclean-4GB": (unclean, 7, "D755", 1, 14),
    "unclean-8GB": (unclean, 8, "D755", 2, 8),
    "bad-blocks-2GB": (bad_blocks, 9, "D514", 1),
    "bad-blocks-8GB": (bad_blocks, 10, "D755", 2),
    "bit-errors-2GB": (bit_errors, 11, "D514", 1),
    "bit-errors-4GB": (bit_errors, 12, "D755", 1),
    "unreadable-tables": (tables_unreadable, 13, "D514", 1),
    "wrong-tables-2GB": (tables_wrong, 14, "D514", 1, 150),
    "wrong-tables-4GB": (tables_wrong, 15, "D755", 1, 60),
    "empty": (empty,),
    "controller": (controller,),
    "blank": (blank,),
    "drive": (drive,),
}


def run(name):
    t = time.time()
    f, *args = PARTS[name]
    try:
        return name, True, f(*args), time.time() - t
    except (Fail, AssertionError, Refused, PowerLoss) as e:
        return name, False, "%s: %s" % (type(e).__name__, e), time.time() - t


if __name__ == "__main__":
    args, jobs = sys.argv[1:], 4
    if args[:1] == ["-j"]:
        jobs, args = int(args[1]), args[2:]
    bad = 0
    with ProcessPoolExecutor(jobs) as ex:
        for name, ok, text, t in ex.map(run, args or PARTS):
            print("%s %-18s %5.1f s  %s" % ("ok  " if ok else "FAIL", name, t,
                                            text), flush=True)
            bad += not ok
    print("%d failed" % bad)
    sys.exit(bad > 0)
