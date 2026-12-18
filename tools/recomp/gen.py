"""Generate C from the arm64 slice of the game's executable.

    python3 tools/recomp/gen.py <MinaTheHollower> <outdir> [--only ADDR,...]

Writes funcs_NNN.c (one C function per guest function), funcs.h, tables.c
(function list, imports, binds, rebases, TLS template) into <outdir>.

Conventions of the generated code (see docs/PLAN.md and runtime/include/recomp.h):
  * guest registers are C locals; Ctx is their home across calls;
  * AAPCS64: a call stores the argument registers the function wrote
    (x0-x8, v0-v7, sp) and reloads x0/x1/v0-v3 afterwards; callee-saved
    registers simply stay in locals;
  * flags: a setter stores its operands (fa/fb or fda/fdb); a consumer reached
    only by setters of one kind compares them directly, otherwise the setters
    also materialize nzcv.
"""

import argparse
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "analysis"))
from a64 import CONDS, SP, ZR, decode, decode_bitmask  # noqa: E402
from macho import MachO  # noqa: E402

ORIG_BASE = 0x100000000
IMAGE_BASE = 0x01000000
THUNK_BASE = 0x00010000

FUNCS_PER_FILE = 400

ARG_X = list(range(9))          # x0-x8
ARG_V = list(range(8))          # v0-v7
RET_X = [0, 1]
RET_V = [0, 1, 2, 3]


JTAB_INDEX = False    # --jtab: jump tables switched on the target's index (i_br)


def rel(a):
    return a - ORIG_BASE + IMAGE_BASE


def cname(a):
    return "f_%x" % (a - ORIG_BASE)


def label(a):
    return "L_%x" % (a - ORIG_BASE)


def hexu(v, sf=1):
    v &= (1 << 64) - 1 if sf else 0xFFFFFFFF
    return ("0x%xull" % v) if sf else ("0x%xu" % v)


def mask(n):
    return (1 << n) - 1


class GenError(Exception):
    pass


# ---------------------------------------------------------------------------
# Program-level information


class Program:
    def __init__(self, path):
        self.m = m = MachO(path)
        self.text = m.section("__TEXT", "__text")
        self.stubs = m.section("__TEXT", "__stubs")
        self.objc_stubs = m.section("__TEXT", "__objc_stubs")

        starts = set(a for a in m.function_starts if self.text.addr <= a < self.text.end)
        # LC_FUNCTION_STARTS misses some functions (static initializers):
        # add named code symbols, static initializers and direct call targets.
        for s in m.symbols:
            if (s.type & 0xE0) == 0 and (s.type & 0x0E) == 0x0E and self.text.addr <= s.value < self.text.end \
                    and s.value % 4 == 0:
                starts.add(s.value)
        mi = m.section("__DATA_CONST", "__mod_init_func")
        if mi:
            for k in range(mi.size // 8):
                a = m.u64(mi.addr + 8 * k)
                if self.text.addr <= a < self.text.end:
                    starts.add(a)
        code = m.read(self.text.addr, self.text.size)
        for off in range(0, len(code), 4):
            w = struct.unpack_from("<I", code, off)[0]
            if (w >> 26) == 0b100101:          # bl
                imm = w & 0x3FFFFFF
                if imm & 0x2000000:
                    imm -= 0x4000000
                t = self.text.addr + off + imm * 4
                if self.text.addr <= t < self.text.end:
                    starts.add(t)
        starts = sorted(starts)
        self.funcs = []
        for i, a in enumerate(starts):
            end = starts[i + 1] if i + 1 < len(starts) else self.text.end
            self.funcs.append((a, end))
        if self.objc_stubs:
            for a in range(self.objc_stubs.addr, self.objc_stubs.end, 32):
                self.funcs.append((a, a + 32))
        self.func_starts = {a for a, _ in self.funcs}
        self.func_end = dict(self.funcs)

        self.names = {}
        self.ctx_sites = {}     # function -> [(callee or None, registers passed through)] (None: unknown)
        self.ctx_entry = {}     # function -> registers read from the context at the entry (None: all)
        for s in m.symbols:
            if (s.type & 0x0E) == 0x0E and s.value in self.func_starts and s.name:
                self.names.setdefault(s.value, s.name)

        # Imports: one index per name, in order of first appearance.
        self.import_index = {}
        self.import_names = []
        stub_map = m.stub_imports()
        for b in m.binds:
            self._imp(b.name)
        # GOT slots of objc_msgSend: the selector stubs that branch through one
        # get a send cache of their own (objc_msgSend_site)
        self.msgsend_got = {b.addr for b in m.binds if b.name == "_objc_msgSend"}
        for name in stub_map.values():
            self._imp(name)
        self.stub_import = {}
        if self.stubs:
            for a in range(self.stubs.addr, self.stubs.end, self.stubs.reserved2):
                if a in stub_map:
                    self.stub_import[a] = self.import_index[stub_map[a]]

        self._code = m.read(self.text.addr, self.text.size)
        self._objc = m.read(self.objc_stubs.addr, self.objc_stubs.size) if self.objc_stubs else b""

    def _imp(self, name):
        if name not in self.import_index:
            self.import_index[name] = len(self.import_names)
            self.import_names.append(name)

    def word(self, a):
        if self.text.addr <= a < self.text.end:
            return struct.unpack_from("<I", self._code, a - self.text.addr)[0]
        if self.objc_stubs and self.objc_stubs.addr <= a < self.objc_stubs.end:
            return struct.unpack_from("<I", self._objc, a - self.objc_stubs.addr)[0]
        return struct.unpack("<I", self.m.read(a, 4))[0]

    def read(self, a, n):
        return self.m.read(a, n)


# ---------------------------------------------------------------------------
# Per-function analysis and lowering


# Lean-memory patches: instruction immediates changed at recompile time.
# ycAudio::Mixer::s_sources is {0xc00 header, 256 CircBufs of {0x20 header,
# 0x40000 bytes of float}, entries of 0x68 bytes at +0x4002c00}: 64 MiB of
# bss. The code builds the CircBuf stride, the capacity and the loop bounds
# with movz/movk of the high half; the offsets of the entries after the array
# stay as they are. With AUDIO_RING bytes per ring (~0.17 s of stereo float
# at 0x10000) the sources take 16 MiB and the rest of the array is never
# touched: the runtime reuses it (g_spare_lo/hi).
AUDIO_RING = 0x10000
_STRIDE, _OLD_STRIDE = AUDIO_RING + 0x20, 0x40020


def _hi(v):
    return (v >> 16) & 0xffff


PATCH_HI16 = {   # address: (high half in the game, high half here)
    # stride 0x40020
    0x1000cb3bc: (0x4, _hi(_STRIDE)),                      # Decoder::ThreadMain
    0x1000cb9a8: (0x4, _hi(_STRIDE)),                      # Decoder::DecodeCtx
    0x1000d02ec: (0x4, _hi(_STRIDE)),                      # Mixer::$_0::~$_0
    0x1000d0424: (0x4, _hi(_STRIDE)), 0x1000d04c0: (0x4, _hi(_STRIDE)),   # Mixer::ThreadMain
    0x1000d09bc: (0x4, _hi(_STRIDE)), 0x1000d1384: (0x4, _hi(_STRIDE)),   # Mixer::MixTrack
    0x100c786bc: (0x4, _hi(_STRIDE)),                      # static init
    # capacity 0x40000
    0x1000cb3cc: (0x4, _hi(AUDIO_RING)),                   # Decoder::ThreadMain
    0x100c786b4: (0x4, _hi(AUDIO_RING)),                   # static init
    # static init: end of the CircBufs, 0xc00 + 256 * stride
    0x100c786c4: (0x400, _hi(0xc00 + 256 * _STRIDE)),
    # ~$_0 walks back from the last CircBuf (+0x18) by -stride, 256 times
    0x1000d02d0: (0x3fc, _hi(0xc00 + 255 * _STRIDE + 0x18)),
    0x1000d02dc: (0xfbff, _hi(-256 * _STRIDE & 0xffffffff)),
    0x1000d02e4: (0xfffb, _hi(-_STRIDE & 0xffffffff)),
}
assert (0xc00 + 255 * _STRIDE + 0x18) & 0xffff == 0x2bf8
assert -256 * _STRIDE & 0xffff == 0xe000 and -_STRIDE & 0xffff == 0xffe0
_patched = set()


def patch_word(addr, w):
    p = PATCH_HI16.get(addr)
    if p is None:
        return w
    old, new = p
    # movz/movk (32 or 64-bit) with hw = 1: imm16 in bits 5..20
    if (w & 0x7f800000) not in (0x52800000, 0x72800000) or (w >> 21) & 3 != 1 or (w >> 5) & 0xffff != old:
        raise SystemExit("patch at %#x: unexpected instruction %#010x" % (addr, w))
    _patched.add(addr)
    return (w & ~(0xffff << 5)) | (new << 5)


# back edges of loops this short with atomics get RT_SPIN (see recomp.h)
SPIN_LOOP_MAX = 40
SPIN_OPS = {"cas", "ldar", "ldop", "ldxr", "stxr"}


class Func:
    def __init__(self, prog, start, end, words=None):
        self.p = prog
        self.start, self.end = start, end
        if words is None:
            words = [prog.word(a) for a in range(start, end, 4)]
        words = [patch_word(start + 4 * k, w) for k, w in enumerate(words)]
        self.insns = [decode(w, start + 4 * k) for k, w in enumerate(words)]
        self.index = {ins.addr: i for i, ins in enumerate(self.insns)}
        self.jtables = {}       # br addr -> list of targets
        self.labels = set()

    def inside(self, a):
        return self.start <= a < self.end

    # -- control flow -----------------------------------------------------

    def analyze(self):
        for ins in self.insns:
            if ins.op in ("b", "bcond", "cbz", "cbnz", "tbz", "tbnz"):
                if self.inside(ins.target):
                    self.labels.add(ins.target)
            elif ins.op == "br":
                t = self.jump_table(ins)
                if t is not None:
                    self.jtables[ins.addr] = t
                    self.labels.update(t)
        self.build_blocks()
        self.flag_flow()

    def jump_table(self, br):
        """Targets of a compiler jump table ending at `br`, or None."""
        i = self.index[br.addr]
        rb = br.rn
        lo = max(0, i - 16)
        add = adr = load = None
        for k in range(i - 1, lo - 1, -1):
            ins = self.insns[k]
            if add is None:
                if ins.op in ("addsub_reg", "addsub_ext") and not ins.sub and not ins.s and ins.rd == rb:
                    add = ins
                continue
            if adr is None and ins.op == "adr" and ins.rd == add.rn:
                adr = ins
            if load is None and ins.op == "ldst" and ins.load and ins.mode == "reg" and ins.rt == add.rm:
                load = ins
            if adr and load:
                break
        if not (add and adr and load):
            return None
        amount = add.amount
        if amount != 2:
            return None
        # table address: adrp + add into load.rn, before the load
        tab = self.const_before(self.index[load.addr], load.rn)
        if tab is None:
            # the table's base loaded far before, kept in a callee-saved register
            # across the loop (NPCPasserbyRect::Update: 350 instructions); the
            # targets must all land inside the function below
            tab = self.const_before(self.index[load.addr], load.rn, 4096)
        if tab is None:
            return None
        n = self.bound_before(self.index[load.addr], load.rm)
        size, signed = load.size, load.signed
        targets = []
        if n is not None and n < 0:          # upper limit: read until a target leaves the function
            limit, n = -n, None
        else:
            limit = n if n is not None else 4096
        for e in range(limit):
            raw = self.p.read(tab + e * size, size)
            v = int.from_bytes(raw, "little", signed=bool(signed))
            if add.op == "addsub_ext" and add.option in (4, 5, 6):  # sxtb/sxth/sxtw
                bitsz = {4: 8, 5: 16, 6: 32}[add.option]
                v &= mask(bitsz)
                if v >> (bitsz - 1):
                    v -= 1 << bitsz
            t = adr.target + (v << 2)
            if not self.inside(t):
                if n is not None:
                    raise GenError("jump table at %#x: target %#x outside function" % (br.addr, t))
                break
            targets.append(t)
        return targets or None

    def const_before(self, i, reg, window=256):
        """Constant value of `reg` before instruction i (adrp/add/adr chains);
        None if it is redefined by anything else."""
        add = 0
        for k in range(i - 1, max(-1, i - window), -1):
            ins = self.insns[k]
            if ins.op == "addsub_imm" and ins.rd == reg and not ins.s and not ins.sub and ins.rn == reg:
                add += ins.imm
                continue
            if ins.op in ("adrp", "adr") and ins.rd == reg:
                return ins.target + add
            if reg in writes(ins):
                if window > 256 and self.leaves(k):
                    continue    # an early return's epilogue restoring it
                return None
        return None

    def leaves(self, k):
        """Instruction k is followed, without any branch or label in between,
        by a return or a tail call out of the function."""
        for j in range(k + 1, min(len(self.insns), k + 24)):
            o = self.insns[j]
            if o.addr in self.labels:
                return False
            if o.op == "ret" or (o.op == "b" and not self.inside(o.target)):
                return True
            if o.op in ("b", "bcond", "cbz", "cbnz", "tbz", "tbnz", "br", "brk", "blr", "bl"):
                return False
        return False

    def bound_before(self, i, reg, depth=0):
        """Entry count of the table indexed by `reg` (from cmp #imm / b.hi), or None.

        Walks back through straight-line code following `mov` copies of the
        index; where the block is entered only by a jump, continues from the
        branches that target it. Stops when the index is redefined."""
        for k in range(i - 1, max(-1, i - 64), -1):
            ins = self.insns[k]
            if ins.op in ("b", "br", "ret", "brk"):
                if depth > 2:
                    return None
                leader = ins.addr + 4
                found = []
                for j, o in enumerate(self.insns):
                    if o.f.get("target") == leader and o.op != "bl":
                        n = self.bound_before(j + 1, reg, depth + 1)
                        if n is not None:
                            found.append(n)
                return max(found, key=abs) if found else None
            if ins.op == "addsub_imm" and ins.s and ins.sub and ins.rd == ZR and ins.rn == reg:
                # a bound check is cmp #n followed by b.hi (n+1 entries) or b.hs (n)
                nxt = self.insns[k + 1] if k + 1 < len(self.insns) else None
                if nxt is not None and nxt.op == "bcond" and nxt.cond in (8, 2):
                    return ins.imm + 1 if nxt.cond == 8 else ins.imm
                continue
            if ins.op == "logic_imm" and ins.opc == "and" and ins.rd == reg and ins.imm < 1024 and ins.imm & (ins.imm + 1) == 0:
                return -(ins.imm + 1)      # an upper limit only (may be a zero-extension)
            if ins.op == "logic_reg" and ins.opc == "orr" and ins.rn == ZR and ins.rd == reg \
                    and ins.amount == 0:
                reg = ins.rm
                continue
            if reg in writes(ins):
                return None
        return None

    def build_blocks(self):
        leaders = {self.start} | self.labels
        for ins in self.insns:
            if ins.op in ("b", "bcond", "cbz", "cbnz", "tbz", "tbnz", "br", "ret", "brk"):
                leaders.add(ins.addr + 4)
        leaders = sorted(a for a in leaders if self.inside(a))
        self.blocks = []
        for j, a in enumerate(leaders):
            e = leaders[j + 1] if j + 1 < len(leaders) else self.end
            self.blocks.append((a, e))
        self.block_of = {}
        for b, (a, e) in enumerate(self.blocks):
            for x in range(a, e, 4):
                self.block_of[x] = b

    def succs(self, b):
        a, e = self.blocks[b]
        last = self.insns[self.index[e - 4]]
        out = []
        op = last.op
        if op == "b":
            if self.inside(last.target):
                out.append(last.target)
        elif op in ("bcond", "cbz", "cbnz", "tbz", "tbnz"):
            if self.inside(last.target):
                out.append(last.target)
            out.append(e)
        elif op == "br":
            out.extend(self.jtables.get(last.addr, []))
        elif op in ("ret", "brk"):
            pass
        else:
            out.append(e)
        return [self.block_of[t] for t in out if t in self.block_of]

    # -- flags --------------------------------------------------------------

    def flag_kind(self, ins):
        """Kind of flags an instruction sets, or None."""
        op = ins.op
        if op in ("addsub_imm", "addsub_reg", "addsub_ext") and ins.s:
            return ("sub" if ins.sub else "add", 64 if ins.sf else 32)
        if op in ("logic_imm", "logic_reg") and ins.opc in ("ands", "bics"):
            return ("logic", 64 if ins.sf else 32)
        if op == "fcmp":
            if ins.ft == 32 and ins.zero:
                return ("fcmpz", 32)       # single against 0.0: tested on its bits (no VFP compare)
            return ("fcmp", 32 if ins.ft == 32 else 0)     # single: compared as float
        if op in ("ccmp", "fccmp"):
            return ("nzcv", 0)
        if op == "adc" and ins.s:
            return ("nzcv", 0)
        return None

    @staticmethod
    def flag_reader(ins):
        if ins.op in ("bcond", "csel", "ccmp", "fccmp", "fcsel"):
            return True
        if ins.op == "adc":
            return True
        return False

    def flag_flow(self):
        nb = len(self.blocks)
        UNK = "U"
        ins_state = {}
        block_in = [None] * nb
        block_in[0] = frozenset([UNK])
        preds_dirty = [0]
        seen = set()
        work = [0]
        while work:
            b = work.pop()
            state = block_in[b]
            a, e = self.blocks[b]
            for x in range(a, e, 4):
                ins = self.insns[self.index[x]]
                ins_state[x] = state
                if self.flag_kind(ins):
                    state = frozenset([x])
                elif ins.op in ("bl", "blr"):
                    state = frozenset([UNK])
            for s in self.succs(b):
                old = block_in[s]
                new = state if old is None else old | state
                if old is None or new != old:
                    block_in[s] = new
                    work.append(s)
        del preds_dirty, seen
        self.materialize = set()
        self.cond_mode = {}       # consumer addr -> ("direct", kind) | ("nzcv",)
        for ins in self.insns:
            if not self.flag_reader(ins):
                continue
            st = ins_state.get(ins.addr)
            if st is None:
                st = frozenset([UNK])        # unreachable code
            kinds = set()
            for s in st:
                kinds.add("U" if s == UNK else self.flag_kind(self.insns[self.index[s]]))
            if ins.op != "adc" and len(kinds) == 1:
                (k,) = kinds
                if k != "U" and k[0] != "nzcv":
                    self.cond_mode[ins.addr] = ("direct", k)
                    continue
            self.cond_mode[ins.addr] = ("nzcv",)
            for s in st:
                if s != UNK:
                    self.materialize.add(s)


def getattr_rd(ins):
    return ins.f.get("rd", ins.f.get("rt"))


CALL_CLOBBERS = frozenset(list(range(19)) + [30])


def writes(ins):
    """General registers an instruction writes (approximation good enough for
    the jump-table analysis)."""
    op = ins.op
    f = ins.f
    if op in ("bl", "blr"):
        return CALL_CLOBBERS
    if op in ("ldst", "ldstp"):
        out = set()
        if f.get("load") and not f.get("fp"):
            out.add(f["rt"])
            if op == "ldstp":
                out.add(f["rt2"])
        if f.get("mode") in ("pre", "post"):
            out.add(f["rn"])
        return out
    if op in ("ldr_lit", "ldar", "ldop"):
        return set() if f.get("fp") else {f["rt"]}
    if op == "cas":
        return {f["rs"]}
    if op in ("fcvti", "fmov_gen") and not f.get("to_fp", False):
        return {f["rd"]}
    if op == "vec" and f.get("name") in ("umov", "smov"):
        return {f["rd"]}
    if op in ("addsub_imm", "addsub_reg", "addsub_ext", "logic_imm", "logic_reg", "movz", "movn",
              "movk", "bfm", "extr", "csel", "dp1", "dp2", "dp3", "adr", "adrp", "adc"):
        return {f["rd"]}
    return set()


# ---------------------------------------------------------------------------


class Lower:
    """Lowers one analyzed function to C."""

    def __init__(self, fn, test_mode=False):
        self.fn = fn
        self.p = fn.p
        self.test_mode = test_mode
        self.elide = set()
        self.sites = []             # store markers, by number: 'call' or 'tail'
        self.site_callee = []       # per store marker: the recompiled function called directly, or None
        self.ins_lines = {}         # instruction -> (first, end) lines of self.out
        self.out = []
        self.xs = set()       # general registers referenced
        self.vs = set()       # vector registers referenced
        self.wx = set()       # general registers written
        self.wv = set()       # vector registers written
        self.uses_sp = False
        self.wrote_sp = False
        self.uses_flags = False
        self.cur = None

    # -- register access ------------------------------------------------------

    def X(self, n, sf=1):
        if n == ZR:
            return "0" if sf else "0u"
        if n == SP:
            self.uses_sp = True
            return "sp" if sf else "(uint32_t)sp"
        self.xs.add(n)
        return "x%d" % n if sf else "(uint32_t)x%d" % n

    def setX(self, n, sf, expr):
        if n == ZR:
            return
        if n == SP:
            self.uses_sp = self.wrote_sp = True
            self.emit("sp = %s;" % (expr if sf else "(uint32_t)(%s)" % expr))
            return
        self.xs.add(n)
        self.wx.add(n)
        self.emit("x%d = %s;" % (n, expr if sf else "(uint32_t)(%s)" % expr))

    def V(self, n):
        self.vs.add(n)
        return "v%d" % n

    def setV(self, n, expr):
        self.vs.add(n)
        self.wv.add(n)
        self.emit("v%d = %s;" % (n, expr))

    def F(self, n, ft):
        v = self.V(n)
        if ft == 32:
            return "%s.f[0]" % v
        if ft == 64:
            return "%s.df[0]" % v
        return "h2f(%s.h[0])" % v

    def setF(self, n, ft, expr):
        if ft == 32:
            self.setV(n, "vset_f32(%s)" % expr)
        elif ft == 64:
            self.setV(n, "vset_f64(%s)" % expr)
        else:
            self.setV(n, "vset_u32(f2h(%s))" % expr)

    def emit(self, s):
        self.out.append("    " + s)

    # -- operand helpers ---------------------------------------------------------

    def shifted(self, rm, shtype, amount, sf):
        v = self.X(rm, sf)
        if amount == 0 and shtype != 3:
            return v
        w = 64 if sf else 32
        t = "uint64_t" if sf else "uint32_t"
        st = "int64_t" if sf else "int32_t"
        if shtype == 0:
            return "((%s)(%s << %d))" % (t, v, amount)
        if shtype == 1:
            return "(%s >> %d)" % (v, amount)
        if shtype == 2:
            return "((%s)((%s)%s >> %d))" % (t, st, v, amount)
        return "ror%d(%s, %d)" % (w, v, amount)

    def extended(self, rm, option, amount, sf):
        raw = self.X(rm, 1)
        e = {0: "(uint64_t)(uint8_t)%s", 1: "(uint64_t)(uint16_t)%s", 2: "(uint64_t)(uint32_t)%s",
             3: "%s", 4: "(uint64_t)(int64_t)(int8_t)%s", 5: "(uint64_t)(int64_t)(int16_t)%s",
             6: "(uint64_t)(int64_t)(int32_t)%s", 7: "%s"}[option] % raw
        if amount:
            e = "(%s << %d)" % (e, amount)
        return e if sf else "(uint32_t)(%s)" % e

    def ea(self, ins):
        """(address expression, writeback line or None) of a load/store."""
        base = self.X(ins.rn, 1)
        if ins.mode == "reg":
            off = self.extended(ins.rm, ins.option, ins.shift, 1)
            return "(%s + %s)" % (base, off), None
        imm = ins.imm
        off = "%s + %d" % (base, imm) if imm > 0 else ("%s - %d" % (base, -imm) if imm < 0 else base)
        if ins.mode == "off":
            return "(%s)" % off, None
        if ins.mode == "pre":
            return "(%s)" % off, (ins.rn, "(%s)" % off)
        return base, (ins.rn, "(%s)" % off)

    # -- condition codes ---------------------------------------------------------

    def cond(self, ins, c):
        """C expression for condition c at a flag consumer."""
        self.uses_flags = True
        name = CONDS[c]
        if name in ("al", "nv"):
            return "1"
        mode = self.fn.cond_mode.get(ins.addr, ("nzcv",))
        if mode[0] == "nzcv":
            return "cond_holds(nzcv, %d)" % c
        kind, w = mode[1]
        if kind == "sub":
            if w == 32:
                a, b, s = "(uint32_t)fa", "(uint32_t)fb", "(int32_t)"
            else:
                a, b, s = "fa", "fb", "(int64_t)"
            r = "(%s - %s)" % (a, b) if w == 64 else "(uint32_t)(%s - %s)" % (a, b)
            ov = "((((%s ^ %s) & (%s ^ %s)) >> %d) & 1)" % (a, b, a, r, w - 1)
            return {
                "eq": "%s == %s" % (a, b), "ne": "%s != %s" % (a, b),
                "hs": "%s >= %s" % (a, b), "lo": "%s < %s" % (a, b),
                "hi": "%s > %s" % (a, b), "ls": "%s <= %s" % (a, b),
                "ge": "%s%s >= %s%s" % (s, a, s, b), "lt": "%s%s < %s%s" % (s, a, s, b),
                "gt": "%s%s > %s%s" % (s, a, s, b), "le": "%s%s <= %s%s" % (s, a, s, b),
                "mi": "%s%s < 0" % (s, r), "pl": "%s%s >= 0" % (s, r),
                "vs": ov, "vc": "!%s" % ov,
            }[name]
        if kind == "logic":
            r, s = ("(uint32_t)fa", "(int32_t)") if w == 32 else ("fa", "(int64_t)")
            return {
                "eq": "%s == 0" % r, "ne": "%s != 0" % r, "mi": "%s%s < 0" % (s, r),
                "pl": "%s%s >= 0" % (s, r), "hs": "0", "lo": "1", "vs": "0", "vc": "1",
                "hi": "0", "ls": "1", "ge": "%s%s >= 0" % (s, r), "lt": "%s%s < 0" % (s, r),
                "gt": "%s%s > 0" % (s, r), "le": "%s%s <= 0" % (s, r),
            }[name]
        if kind == "add":
            if w == 32:
                return "cond_holds(flags_add32((uint32_t)fa, (uint32_t)fb), %d)" % c
            return "cond_holds(flags_add64(fa, fb), %d)" % c
        if kind == "fcmpz":
            # x against +0.0 on x's bits u (exact: -0 equals 0, NaN unordered); the VFP compare and
            # its flag transfer (vcmp, vmrs) stall the Vita's core
            u = "((uint32_t)fa)"
            eq = "((%s & 0x7fffffffu) == 0)" % u
            gt = "((int32_t)%s > 0 && %s <= 0x7f800000u)" % (u, u)
            lt = "(%s > 0x80000000u && %s <= 0xff800000u)" % (u, u)
            nan = "((%s & 0x7fffffffu) > 0x7f800000u)" % u
            return {
                "eq": eq, "ne": "!%s" % eq,
                "gt": gt, "le": "!%s" % gt,
                "ge": "(%s || %s)" % (gt, eq), "lt": "!(%s || %s)" % (gt, eq),
                "mi": lt, "pl": "!%s" % lt, "lo": lt, "hs": "!%s" % lt,
                "ls": "(%s || %s)" % (lt, eq), "hi": "!(%s || %s)" % (lt, eq),
                "vs": nan, "vc": "!%s" % nan,
            }[name]
        if kind == "fcmp":
            a, b = ("ffa", "ffb") if w == 32 else ("fda", "fdb")
            return {
                "eq": "%s == %s" % (a, b), "ne": "!(%s == %s)" % (a, b),
                "hs": "!(%s < %s)" % (a, b), "lo": "%s < %s" % (a, b),
                "mi": "%s < %s" % (a, b), "pl": "!(%s < %s)" % (a, b),
                "vs": "(%s != %s || %s != %s)" % (a, a, b, b),
                "vc": "(%s == %s && %s == %s)" % (a, a, b, b),
                "hi": "!(%s <= %s)" % (a, b), "ls": "%s <= %s" % (a, b),
                "ge": "%s >= %s" % (a, b), "lt": "!(%s >= %s)" % (a, b),
                "gt": "%s > %s" % (a, b), "le": "!(%s > %s)" % (a, b),
            }[name]
        raise GenError("bad flag kind %r" % (kind,))

    def set_flags(self, ins, kind, a, b):
        """Flag setter: operands into fa/fb (or fda/fdb), nzcv if needed."""
        self.uses_flags = True
        k, w = kind
        if k == "fcmpz":
            self.emit("fa = %s;" % a)
            if ins.addr in self.fn.materialize:
                self.emit("nzcv = flags_fcmp(u2f((uint32_t)fa), 0.0f);")
            return
        if k == "fcmp":
            fa_, fb_ = ("ffa", "ffb") if w == 32 else ("fda", "fdb")
            self.emit("%s = %s; %s = %s;" % (fa_, a, fb_, b))
            if ins.addr in self.fn.materialize:
                self.emit("nzcv = flags_fcmp(%s, %s);" % (fa_, fb_))
            return
        self.emit("fa = %s; fb = %s;" % (a, b) if b is not None else "fa = %s;" % a)
        if ins.addr in self.fn.materialize:
            if k == "logic":
                self.emit("nzcv = flags_logic%d(%sfa);" % (w, "(uint32_t)" if w == 32 else ""))
            else:
                cast = "(uint32_t)" if w == 32 else ""
                self.emit("nzcv = flags_%s%d(%sfa, %sfb);" % (k, w, cast, cast))

    # -- calls and control flow -------------------------------------------------

    def store_marker(self, kind, callee=None):
        """@STORE#k@: the stores before a call (finish() puts there the argument
        registers that may have changed since the last call; kind 'call': the
        path goes on after it, 'tail': it returns)."""
        k = len(self.sites)
        self.sites.append(kind)
        self.site_callee.append(callee)
        return "@STORE#%d@" % k

    def call_seq(self, call, callee=None):
        m = self.store_marker("call", callee)
        self.emit(m)
        self.emit(call)
        self.emit("@RELOAD#%s@" % m[7:-1])

    def tail_seq(self, call, callee=None):
        self.emit(self.store_marker("tail", callee))
        self.emit(call)
        self.emit("return;")

    def call_target(self, t):
        """C call statement for a direct call/jump to guest address t."""
        if t in self.p.func_starts:
            return "%s(c);" % cname(t)
        if t in self.p.stub_import:
            idx = self.p.stub_import[t]
            return "IMPORT_CALL(c, %d); /* %s */" % (idx, self.p.import_names[idx])
        return "rt_bad_jump(c, 0x%xu, 0x%xull);" % (rel(self.cur.addr), rel(t))

    def goto(self, t):
        """Statement for a branch to t (local label or tail call)."""
        if self.fn.inside(t):
            if t in self.fn.labels:
                if self.spin_loop(t):
                    return "{ RT_SPIN(c); goto %s; }" % label(t)
                return "goto %s;" % label(t)
            raise GenError("branch to %#x without label" % t)
        return "{ %s %s return; }" % (self.store_marker("tail"), self.call_target(t))

    def spin_loop(self, t):
        """A back edge to t closing a small loop with atomics: a spin-wait."""
        a = self.cur.addr
        if t > a or a - t > 4 * SPIN_LOOP_MAX:
            return False
        i, j = self.fn.index.get(t), self.fn.index.get(a)
        if i is None or j is None:
            return False
        return any(ins.op in SPIN_OPS for ins in self.fn.insns[i:j + 1])

    def branch_if(self, cond, t):
        self.emit("if (%s) %s" % (cond, self.goto(t)))

    # -- main ---------------------------------------------------------------------------

    def callee_saved_elision(self):
        """Saves of x19-x28/d8-d15 in the opening run of stack stores, and their
        reloads in an epilogue (only reloads and sp adjustments up to the exit):
        the recompiled code keeps those registers in C locals and never writes
        them back to the context, so the caller's values are intact without
        them. x29/x30 stay (frame chain). The sp writeback still happens."""
        if self.test_mode or os.environ.get("MINA_GEN_SAFE"):     # MINA_GEN_SAFE=1: kept (to rule it out)
            return set()
        SP_REG = 32                             # a64.py's number for sp

        def callee(ins, r):
            return (19 <= r <= 28) if not ins.fp else (ins.size == 8 and 8 <= r <= 15)

        def regs(ins):
            return [ins.rt, ins.rt2] if ins.op == "ldstp" else [ins.rt]

        def sp_adjust(ins):
            return ins.op == "addsub_imm" and not ins.s and ins.rn == SP_REG and ins.rd in (29, SP_REG)

        elide = set()
        insns = self.fn.insns
        for ins in insns:                       # the prologue
            if ins.op in ("ldst", "ldstp") and not ins.load and ins.rn == SP_REG:
                if all(callee(ins, r) for r in regs(ins)):
                    elide.add(ins.addr)
                continue
            if sp_adjust(ins) or ins.op == "hint":
                continue
            break
        for i, ins in enumerate(insns):         # epilogues
            if not (ins.op in ("ldst", "ldstp") and ins.load and ins.rn == SP_REG and
                    all(callee(ins, r) for r in regs(ins))):
                continue
            ok = False
            for nxt in insns[i + 1:]:
                if nxt.op in ("ldst", "ldstp") and nxt.load and nxt.rn == SP_REG and \
                        all(callee(nxt, r) or (not nxt.fp and r in (29, 30)) for r in regs(nxt)):
                    continue
                if sp_adjust(nxt) or nxt.op == "hint":
                    continue
                # an exit: not a jump table's br (it stays in the function: a
                # register reloaded right before it is live in the cases)
                ok = nxt.op == "ret" or (nxt.op == "br" and nxt.addr not in self.fn.jtables) or \
                    (nxt.op == "b" and not self.fn.inside(nxt.target))
                break
            if ok:
                elide.add(ins.addr)
        return elide

    def stack_promotion(self):
        """Spill slots in C locals. A stack slot (offset from the entry sp, size)
        that only this function's sp/x29-relative accesses reach - inside the
        frame, below every address of the frame that escapes (add xN, sp, #k
        and the like), every store to its bytes of exactly that offset and
        size - is loaded from a local where all paths from the entry have
        stored it. Stores still write guest memory (write-through): whatever
        else reads the frame (stack arguments, escaped pointers) sees what it
        saw. Unknown uses of sp or x29: none (the function is left as is).
        Returns {insn addr: [per element: None | ('S', slot) | ('L', slot, local)]}."""
        self.slot_size = {}
        if self.test_mode or not os.environ.get("MINA_GEN_PROMOTE"):
            return {}
        fn = self.fn
        if not getattr(fn, "blocks", None):
            return {}
        insns = fn.insns
        nb = len(fn.blocks)
        succ = [fn.succs(b) for b in range(nb)]
        preds = [[] for _ in range(nb)]
        for b in range(nb):
            for t in succ[b]:
                preds[t].append(b)
        FB_REG = 29

        class Bail(Exception):
            pass

        def mem_elems(ins, delta, fb):
            """[(offset, size, load, fp, element)] of an sp/x29-based access, or None."""
            if ins.op not in ("ldst", "ldstp") or ins.rn not in (SP, FB_REG):
                return None
            if ins.mode == "reg":
                raise Bail()
            if ins.rn == SP:
                base = delta
            else:
                if fb is None or ins.mode != "off":
                    raise Bail()
                base = fb
            off = base + (ins.imm if ins.mode in ("off", "pre") else 0)
            n = 2 if ins.op == "ldstp" else 1
            return [(off + k * ins.size, ins.size, ins.load, ins.fp, k) for k in range(n)]

        try:
            # sp relative to the entry at each instruction (forward, must agree)
            delta_at = {}
            fb = None
            fb_setup = None
            restores = set()
            for ins in insns:
                if ins.op == "addsub_imm" and ins.rd == FB_REG and ins.rn == SP and not ins.sub and not ins.s:
                    if fb_setup is not None:
                        raise Bail()
                    fb_setup = ins.addr
            din = [None] * nb
            entry = fn.block_of.get(fn.start)
            if entry is None:
                return {}
            din[entry] = 0
            work = [entry]
            while work:
                b = work.pop()
                d = din[b]
                a, e = fn.blocks[b]
                for x in range(a, e, 4):
                    ins = insns[fn.index[x]]
                    delta_at[x] = d
                    if ins.addr == fb_setup:
                        v = d + ins.imm
                        if fb is not None and fb != v:
                            raise Bail()
                        fb = v
                    if ins.op == "addsub_imm" and ins.rd == SP:
                        if ins.rn == SP:
                            d = d - ins.imm if ins.sub else d + ins.imm
                        elif ins.rn == FB_REG and fb is not None:
                            d = fb - ins.imm if ins.sub else fb + ins.imm
                        else:
                            raise Bail()
                    elif ins.op in ("ldst", "ldstp") and ins.rn == SP and ins.mode in ("pre", "post"):
                        d += ins.imm
                    elif ins.f.get("rd") == SP:
                        raise Bail()
                for t in succ[b]:
                    if din[t] is None:
                        din[t] = d
                        work.append(t)
                    elif din[t] != d:
                        raise Bail()
            # a block the analysis does not reach must not touch the frame
            for b in range(nb):
                if din[b] is not None:
                    continue
                a, e = fn.blocks[b]
                for x in range(a, e, 4):
                    ins = insns[fn.index[x]]
                    f = ins.f
                    if SP in [f.get(k) for k in ("rn", "rm", "rd", "rt")] or \
                            (fb_setup is not None and FB_REG in [f.get(k) for k in ("rn", "rm", "rd", "rt", "rt2")]):
                        raise Bail()
            # accesses, escapes, x29
            esc = 0                 # escaped addresses are below the entry sp; 0: none
            accesses = {}           # addr -> elems
            for b in range(nb):
                if din[b] is None:
                    continue
                a, e = fn.blocks[b]
                restored = False
                for x in range(a, e, 4):
                    ins = insns[fn.index[x]]
                    d = delta_at[x]
                    if x in self.elide:
                        continue
                    if FB_REG in writes(ins) and x != fb_setup:
                        # only the epilogue's reload of the caller's x29, in a block that leaves
                        if not (ins.op in ("ldst", "ldstp") and ins.load and not ins.fp and ins.rn == SP) or succ[b]:
                            raise Bail()
                        restored = True
                    el = mem_elems(ins, d, fb)
                    if el is not None:
                        if ins.rn == FB_REG and restored:
                            raise Bail()
                        accesses[x] = el
                        if not ins.load and not ins.fp:
                            regs = [ins.rt, ins.rt2] if ins.op == "ldstp" else [ins.rt]
                            if FB_REG in regs and fb is not None and fb_setup is not None and \
                                    fn.index[x] > fn.index[fb_setup]:
                                esc = min(esc, fb)          # the frame pointer stored somewhere
                        continue
                    if x == fb_setup:
                        continue
                    if ins.op == "addsub_imm" and ins.rd == SP:
                        continue
                    f = ins.f
                    srcs = [f.get(k) for k in ("rn", "rm", "ra", "rs", "rt", "rt2")]
                    if SP in srcs:
                        if ins.op == "addsub_imm" and ins.rn == SP:
                            esc = min(esc, d - ins.imm if ins.sub else d + ins.imm)
                            continue
                        raise Bail()
                    if FB_REG in srcs:
                        if fb is None:
                            continue        # x29 is not a frame pointer here
                        if ins.op == "addsub_imm" and ins.rn == FB_REG:
                            esc = min(esc, fb - ins.imm if ins.sub else fb + ins.imm)
                        else:
                            esc = min(esc, fb)
            # promotable slots
            stores = {}
            loads = set()
            for x, el in accesses.items():
                for (off, size, load, fp, k) in el:
                    (loads.add((off, size)) if load else stores.setdefault((off, size), []).append(x))
            limit = min(esc, 0)
            ok = set()
            for (off, size) in stores:
                if off + size > limit:
                    continue
                clash = False
                for (o2, s2) in stores:
                    if (o2, s2) != (off, size) and o2 < off + size and off < o2 + s2:
                        clash = True
                        break
                if not clash:
                    ok.add((off, size))
            ok &= loads
            if not ok:
                return {}
            slot_id = {k: i for i, k in enumerate(sorted(ok))}
            # stored on every path from the entry (forward, intersection)
            allslots = frozenset(slot_id.values())

            def transfer(b, w):
                a, e = fn.blocks[b]
                w = set(w)
                rec = {}
                for x in range(a, e, 4):
                    el = accesses.get(x)
                    if not el:
                        continue
                    r = []
                    for (off, size, load, fp, k) in el:
                        sid = slot_id.get((off, size))
                        if sid is None:
                            r.append(None)
                        elif load:
                            r.append(("L", sid, sid in w))
                        else:
                            r.append(("S", sid))
                    # a pair's loads see the state before the instruction, stores after
                    for t in r:
                        if t and t[0] == "S":
                            w.add(t[1])
                    rec[x] = r
                return w, rec

            win_out = {}
            win = {b: (frozenset() if b == entry else allslots) for b in range(nb) if din[b] is not None}
            changed = True
            while changed:
                changed = False
                for b in sorted(win):
                    if b != entry:
                        ps = [win_out.get(p, allslots) for p in preds[b] if p in win]
                        cur = frozenset.intersection(*ps) if ps else frozenset()
                        if cur != win[b]:
                            win[b] = cur
                            changed = True
                    out, _ = transfer(b, win[b])
                    out = frozenset(out)
                    if win_out.get(b) != out:
                        win_out[b] = out
                        changed = True
            promo = {}
            for b in win:
                _, rec = transfer(b, win[b])
                promo.update(rec)
            for (off, size), i in slot_id.items():
                self.slot_size[i] = size
            return promo
        except Bail:
            self.slot_size = {}
            return {}
        except (KeyError, AttributeError, IndexError, TypeError):
            # an instruction form the analysis does not know: left as is
            self.slot_size = {}
            return {}

    def run(self):
        fn = self.fn
        last = None
        self.elide = self.callee_saved_elision()
        self.promo = self.stack_promotion()
        self.promo_check = bool(os.environ.get("MINA_GEN_PROMOTE_CHECK"))
        for ins in fn.insns:
            if ins.addr in fn.labels:
                self.out.append("%s:" % label(ins.addr))
            if ins.addr in HOOKS:
                name, target, hargs = HOOKS[ins.addr]
                if target not in fn.labels:
                    raise SystemExit("hook %s at %#x: %#x is not a label of its function" % (name, ins.addr, target))
                self.out.append("    { extern int %s(Ctx *c%s, uint64_t sp); if (%s(c%s, sp)) goto %s; }"
                                % (name, "".join(", uint64_t a%d" % i for i in range(len(hargs))), name,
                                   "".join(", " + a for a in hargs), label(target)))
            self.cur = ins
            first = len(self.out)
            getattr(self, "i_" + ins.op, self.i_unknown)(ins)
            self.ins_lines[ins.addr] = (first, len(self.out))
            last = ins
        if last is not None and last.op not in ("b", "br", "ret", "brk"):
            nxt = fn.end
            if nxt in self.p.func_starts:
                self.emit("/* falls into the next function */")
                self.tail_seq("%s(c);" % cname(nxt), nxt)
            else:
                self.emit("rt_bad_jump(c, 0x%xu, 0x%xull);" % (rel(last.addr), rel(nxt)))
        return self.finish()

    def finish(self):
        fn = self.fn
        store = []
        for r in ARG_X:
            if r in self.wx:
                store.append("c->x[%d] = x%d;" % (r, r))
        for r in ARG_V:
            if r in self.wv:
                store.append("c->v[%d] = v%d;" % (r, r))
        if self.wrote_sp:
            store.append("c->sp = sp;")
        reload = []
        for r in RET_X:
            if r in self.xs:
                reload.append("x%d = c->x[%d];" % (r, r))
        for r in RET_V:
            if r in self.vs:
                reload.append("v%d = c->v[%d];" % (r, r))
        ret = []
        for r in (sorted(self.xs) if self.test_mode else RET_X):
            if r in self.xs:
                ret.append("c->x[%d] = x%d;" % (r, r))
        for r in (sorted(self.vs) if self.test_mode else RET_V):
            if r in self.vs:
                ret.append("c->v[%d] = v%d;" % (r, r))
        if self.test_mode and self.uses_flags:
            ret.append("c->nzcv = nzcv;")
        s_store, s_reload, s_ret = " ".join(store), " ".join(reload), " ".join(ret)
        site_stores = self.site_stores()
        entry_live, site_reloads = self.liveness()
        self.p.ctx_entry[fn.start] = None if entry_live is None else frozenset(entry_live)
        if self.sites and fn.start not in self.p.ctx_sites:
            self.p.ctx_sites[fn.start] = None

        name = self.p.names.get(fn.start, "")
        lines = ["/* %s */" % name.replace("*/", "* /") if name else "/* sub_%x */" % fn.start,
                 "void %s(Ctx *c)" % cname(fn.start), "{",
                 "    uint8_t *const gm = g_mem; (void)gm;"]
        # under the ABI nothing comes in x9-x18 or v16-v31 (scratch): they start
        # at 0 instead of a load (dead when written first, which the compiler sees)
        def x_init(r):
            if self.test_mode:
                return "x%d = c->x[%d]" % (r, r)
            if (9 <= r <= 18) or (entry_live is not None and "x%d" % r not in entry_live):
                return "x%d = 0" % r
            return "x%d = c->x[%d]" % (r, r)

        def v_init(r):
            if self.test_mode:
                return "v%d = c->v[%d]" % (r, r)
            if r >= 16 or (entry_live is not None and "v%d" % r not in entry_live):
                return "v%d = vzero()" % r
            return "v%d = c->v[%d]" % (r, r)
        if self.xs:
            lines.append("    uint64_t " + ", ".join(x_init(r) for r in sorted(self.xs)) + ";")
        if self.uses_sp or self.wrote_sp:
            lines.append("    uint64_t sp = c->sp;")
        if self.vs:
            lines.append("    V128 " + ", ".join(v_init(r) for r in sorted(self.vs)) + ";")
        if self.slot_size:
            sx = ["s%d_ = 0" % i for i, z in sorted(self.slot_size.items()) if z != 16]
            sv = ["s%d_ = vzero()" % i for i, z in sorted(self.slot_size.items()) if z == 16]
            if sx:
                lines.append("    uint64_t " + ", ".join(sx) + ";")
            if sv:
                lines.append("    V128 " + ", ".join(sv) + ";")
        if self.uses_flags:
            lines.append("    uint64_t fa = 0, fb = 0; double fda = 0, fdb = 0; float ffa = 0, ffb = 0; uint32_t nzcv = %s;"
                         % ("c->nzcv" if self.test_mode else "0"))
            lines.append("    (void)fa; (void)fb; (void)fda; (void)fdb; (void)ffa; (void)ffb; (void)nzcv;")
        for l in self.out:
            if "@STORE#" in l:
                l = re.sub(r"@STORE#(\d+)@", lambda m: site_stores.get(int(m.group(1)), s_store), l)
            if "@RELOAD#" in l:
                l = re.sub(r"@RELOAD#(\d+)@", lambda m: site_reloads.get(int(m.group(1)), s_reload), l)
            l = l.replace("@STORE@", s_store).replace("@RELOAD@", s_reload).replace("@RET@", s_ret)
            if l.strip():
                lines.append(l)
        lines.append("}")
        return "\n".join(lines) + "\n"

    ASSIGN = re.compile(r"(?<![\w.>])(x\d+|v\d+)(?:\.\w+\[\d+\])?\s*=(?!=)")
    MARK = re.compile(r"@STORE#(\d+)@")

    def site_stores(self):
        """Per store marker: the argument registers that may have been written
        since the function's entry or its last call, on any path (a forward
        dataflow over the blocks; what is written is read off the emitted
        assignments). After a call the callee may have changed any of them, but
        under the ABI the code does not read them again without writing them.
        sp is stored at every call when the function writes it (callees leave
        c->sp lowered)."""
        fn = self.fn
        if self.test_mode or not self.sites or not getattr(fn, "blocks", None):
            return {}
        args = {"x%d" % r for r in ARG_X} | {"v%d" % r for r in ARG_V}
        # events per instruction, in order: ('def', reg) / ('site', k)
        events = {}
        for addr, (a, e) in self.ins_lines.items():
            ev = []
            for l in self.out[a:e]:
                pos = []
                for m in self.MARK.finditer(l):
                    pos.append((m.start(), ("site", int(m.group(1)))))
                for m in self.ASSIGN.finditer(l):
                    if m.group(1) in args:
                        pos.append((m.start(), ("def", m.group(1))))
                ev.extend(x for _, x in sorted(pos))
            events[addr] = ev
        nb = len(fn.blocks)
        preds = [[] for _ in range(nb)]
        for b in range(nb):
            for t in fn.succs(b):
                preds[t].append(b)
        dirty_at = {}

        def run_block(b, cur, record):
            a, e = fn.blocks[b]
            cur = set(cur)
            for x in range(a, e, 4):
                for kind, v in events.get(x, ()):
                    if kind == "def":
                        cur.add(v)
                    else:
                        if record:
                            dirty_at.setdefault(v, set()).update(cur)
                        if self.sites[v] == "call":
                            cur = set()
            return cur

        inn = [set() for _ in range(nb)]
        out = [None] * nb
        work = list(range(nb))
        while work:
            b = work.pop()
            new_in = set()
            for p in preds[b]:
                if out[p] is not None:
                    new_in |= out[p]
            if out[b] is not None and new_in == inn[b]:
                continue
            inn[b] = new_in
            o = run_block(b, new_in, False)
            if o != out[b]:
                out[b] = o
                work.extend(t for t in fn.succs(b))
            elif out[b] is None:
                out[b] = o
        for b in range(nb):
            run_block(b, inn[b], True)
        res = {}
        info = []
        for k in range(len(self.sites)):
            d = dirty_at.get(k, set())
            st = ["c->x[%d] = x%d;" % (r, r) for r in ARG_X if "x%d" % r in d and r in self.wx]
            st += ["c->v[%d] = v%d;" % (r, r) for r in ARG_V if "v%d" % r in d and r in self.wv]
            if self.wrote_sp:
                st.append("c->sp = sp;")
            callee = self.site_callee[k] if k < len(self.site_callee) else None
            stored = {t for t in d if (t[0] == "x" and int(t[1:]) in self.wx) or (t[0] == "v" and int(t[1:]) in self.wv)}
            # what the callee finds in the context as it was at the entry: a pass-through
            info.append((callee, frozenset(args - stored)))
            res[k] = ("/*CS:%x*/ " % callee if callee is not None else "") + " ".join(st)
        self.p.ctx_sites[fn.start] = info
        return res

    TOKEN = re.compile(r"(?<![\w.>])(x\d+|v\d+)(?!\w)")
    LANE_ASSIGN = re.compile(r"(?<![\w.>])(x\d+|v\d+)\.\w+\[\d+\]\s*=(?!=)")

    def liveness(self):
        """Backward liveness over the blocks: the registers read before being
        written from the entry (only those are loaded from the context) and
        after each call (only those of the results are reloaded). Uses and
        definitions are read off the emitted C; a lane write is a use too; a
        store marker uses what it stores, a return uses the result registers."""
        fn = self.fn
        if self.test_mode or not getattr(fn, "blocks", None):
            return None, {}
        stores = self.site_stores()
        ret_regs = {"x%d" % r for r in RET_X} | {"v%d" % r for r in RET_V}

        def stored(k):
            return set(re.findall(r"= (x\d+|v\d+);", stores.get(k, "")))

        # per instruction, the backward transfer as a list of steps (in program order)
        steps = {}
        for addr, (a, e) in self.ins_lines.items():
            st = []
            for l in self.out[a:e]:
                t = l.strip()
                if t == "return;":
                    st.append(("kill_all",))
                    continue
                if t == "@RET@":
                    st.append(("use", ret_regs))
                    continue
                m = re.fullmatch(r"@STORE#(\d+)@", t)
                if m:
                    st.append(("use", stored(int(m.group(1)))))
                    continue
                m = re.fullmatch(r"@RELOAD#(\d+)@", t)
                if m:
                    st.append(("reload", int(m.group(1))))
                    continue
                uses, defs = set(), set()
                for mm in self.MARK.finditer(l):          # a conditional tail call inside the line
                    uses |= stored(int(mm.group(1)))
                lane = {mm.group(1) for mm in self.LANE_ASSIGN.finditer(l)}
                full = {mm.group(1) for mm in self.ASSIGN.finditer(l)} - lane
                for mm in self.TOKEN.finditer(l):
                    uses.add(mm.group(1))
                # a register only assigned on this line is not a use of it,
                # unless it also appears elsewhere on the line (conservative)
                for r in full:
                    if len(re.findall(r"(?<![\w.>])%s(?!\w)" % r, l)) == 1:
                        uses.discard(r)
                defs = full
                st.append(("line", uses, defs))
            steps[addr] = st
        reload_live = {}

        def transfer(b, live, record):
            a, e = fn.blocks[b]
            live = set(live)
            for x in range(e - 4, a - 4, -4):
                for step in reversed(steps.get(x, ())):
                    if step[0] == "kill_all":
                        live = set()
                    elif step[0] == "use":
                        live |= step[1]
                    elif step[0] == "reload":
                        if record:
                            reload_live[step[1]] = set(live)
                        live -= ret_regs
                    else:
                        live -= step[2]
                        live |= step[1]
            return live

        nb = len(fn.blocks)
        live_in = [set() for _ in range(nb)]
        changed = True
        while changed:
            changed = False
            for b in reversed(range(nb)):
                out = set()
                for t in fn.succs(b):
                    out |= live_in[t]
                new = transfer(b, out, False)
                if new != live_in[b]:
                    live_in[b] = new
                    changed = True
        for b in range(nb):
            out = set()
            for t in fn.succs(b):
                out |= live_in[t]
            transfer(b, out, True)
        entry = fn.block_of.get(fn.start)
        entry_live = live_in[entry] if entry is not None else None
        reloads = {}
        for k, live in reload_live.items():
            rl = ["x%d = c->x[%d];" % (r, r) for r in RET_X if "x%d" % r in live and r in self.xs]
            rl += ["v%d = c->v[%d];" % (r, r) for r in RET_V if "v%d" % r in live and r in self.vs]
            reloads[k] = " ".join(rl)
        return entry_live, reloads

    def i_unknown(self, ins):
        self.emit('rt_unimpl(c, 0x%xu, "%s");' % (rel(ins.addr), ins.op))

    def i_unk(self, ins):
        self.emit('rt_unimpl(c, 0x%xu, "undecoded %08x");' % (rel(ins.addr), ins.word))

    # -- branches -------------------------------------------------------------------

    def i_b(self, ins):
        if self.fn.inside(ins.target):
            self.emit(self.goto(ins.target))
        else:
            self.tail_seq(self.call_target(ins.target),
                          ins.target if ins.target in self.p.func_starts else None)

    def i_bl(self, ins):
        self.xs.add(30)
        self.wx.add(30)
        self.emit("x30 = 0x%xull;" % rel(ins.addr + 4))
        self.call_seq(self.call_target(ins.target), ins.target if ins.target in self.p.func_starts else None)

    def i_bcond(self, ins):
        self.branch_if(self.cond(ins, ins.cond), ins.target)

    def i_cbz(self, ins):
        self.branch_if("%s == 0" % self.X(ins.rt, ins.sf), ins.target)

    def i_cbnz(self, ins):
        self.branch_if("%s != 0" % self.X(ins.rt, ins.sf), ins.target)

    def i_tbz(self, ins):
        self.branch_if("!((%s >> %d) & 1)" % (self.X(ins.rt, 1), ins.bit), ins.target)

    def i_tbnz(self, ins):
        self.branch_if("((%s >> %d) & 1)" % (self.X(ins.rt, 1), ins.bit), ins.target)

    def i_br(self, ins):
        targets = self.fn.jtables.get(ins.addr)
        r = self.X(ins.rn, 1)
        if targets and JTAB_INDEX:
            # (--jtab) the same targets by their index from the lowest: a switch over small dense
            # 32-bit values (a table for GCC) instead of 64-bit addresses (a tree of compares);
            # any other value goes to rt_bad_jump as before
            ts = sorted(set(targets))
            base = ts[0]
            span = ts[-1] - base
            self.emit("{ const uint64_t d_ = %s - 0x%xull;" % (r, rel(base)))
            self.emit("if (d_ <= 0x%xull && !(d_ & 3)) switch ((uint32_t)(d_ >> 2)) {" % span)
            for t in ts:
                assert (t - base) % 4 == 0
                self.emit("case %du: goto %s;" % ((t - base) >> 2, label(t)))
            self.emit("}")
            self.emit("rt_bad_jump(c, 0x%xu, %s); }" % (rel(ins.addr), r))
            return
        if targets:
            self.emit("switch (%s) {" % r)
            for t in sorted(set(targets)):
                self.emit("case 0x%xull: goto %s;" % (rel(t), label(t)))
            self.emit("default: rt_bad_jump(c, 0x%xu, %s);" % (rel(ins.addr), r))
            self.emit("}")
            return
        if self.msgsend_stub():
            self.tail_seq("{ extern void objc_msgSend_site(Ctx *, uint32_t, const void **); "
                          "static const void *site_; objc_msgSend_site(c, (uint32_t)%s, &site_); }" % self.X(1, 1))
            return
        self.tail_seq("{ static const GuestFunc *ic_; RT_CALL_IC(c, %s, ic_); }" % r)

    def msgsend_stub(self):
        """An _objc_msgSend$sel stub: x1 = the selector, then br x16 = objc_msgSend."""
        st = self.p.objc_stubs
        if not st or not (st.addr <= self.fn.start < st.end) or self.test_mode:
            return False
        page = got = None
        for ins in self.fn.insns:
            if ins.op == "adrp" and ins.rd == 16:
                page = ins.target
            elif ins.op == "ldst" and ins.load and ins.rt == 16 and ins.rn == 16 and ins.mode == "off" \
                    and ins.size == 8 and page is not None:
                got = page + ins.imm
        return got in self.p.msgsend_got

    def i_blr(self, ins):
        r = self.X(ins.rn, 1)
        self.emit("{ uint64_t t_ = %s;" % r)
        self.xs.add(30)
        self.wx.add(30)
        self.emit("x30 = 0x%xull;" % rel(ins.addr + 4))
        self.call_seq("static const GuestFunc *ic_; RT_CALL_IC(c, t_, ic_); }")

    def i_ret(self, ins):
        self.emit("@RET@")
        self.emit("return;")

    def i_brk(self, ins):
        self.emit("rt_trap(c, 0x%xu, %d);" % (rel(ins.addr), ins.imm))

    def i_hint(self, ins):
        if ins.imm in (1, 2):         # yield, wfe: spin-wait hints
            self.emit("RT_SPIN(c);")

    def i_barrier(self, ins):
        self.emit("__atomic_thread_fence(__ATOMIC_SEQ_CST);")

    def i_prfm(self, ins):
        pass

    # -- data processing (immediate) ----------------------------------------------------

    def i_adr(self, ins):
        self.setX(ins.rd, 1, "0x%xull" % rel(ins.target))

    def i_adrp(self, ins):
        self.setX(ins.rd, 1, "0x%xull" % rel(ins.target))

    def i_addsub_imm(self, ins):
        sf = ins.sf
        a = self.X(ins.rn, sf)
        if ins.s:
            self.set_flags(ins, ("sub" if ins.sub else "add", 64 if sf else 32), a, hexu(ins.imm, sf))
        if ins.rd == ZR and ins.s:
            return
        if ins.imm == 0:
            expr = a
        else:
            expr = "%s %s %s" % (a, "-" if ins.sub else "+", hexu(ins.imm, sf))
        self.setX(ins.rd, sf, expr)

    def i_addsub_reg(self, ins):
        sf = ins.sf
        a = self.X(ins.rn, sf)
        b = self.shifted(ins.rm, ins.shtype, ins.amount, sf)
        if ins.s:
            self.set_flags(ins, ("sub" if ins.sub else "add", 64 if sf else 32), a, b)
            if ins.rd == ZR:
                return
        self.setX(ins.rd, sf, "%s %s %s" % (a, "-" if ins.sub else "+", b))

    def i_addsub_ext(self, ins):
        sf = ins.sf
        a = self.X(ins.rn, sf)
        b = self.extended(ins.rm, ins.option, ins.amount, sf)
        if ins.s:
            self.set_flags(ins, ("sub" if ins.sub else "add", 64 if sf else 32), a, b)
            if ins.rd == ZR:
                return
        self.setX(ins.rd, sf, "%s %s %s" % (a, "-" if ins.sub else "+", b))

    def logic(self, ins, a, b, opc):
        sf = ins.sf
        op = {"and": "&", "ands": "&", "orr": "|", "eor": "^"}[opc]
        expr = "(%s %s %s)" % (a, op, b)
        if opc == "orr" and a in ("0", "0u"):
            expr = b
        if opc == "ands":
            self.set_flags(ins, ("logic", 64 if sf else 32), expr, None)
            if ins.rd == ZR:
                return
            expr = "fa"
        self.setX(ins.rd, sf, expr)

    def i_logic_imm(self, ins):
        self.logic(ins, self.X(ins.rn, ins.sf), hexu(ins.imm, ins.sf), ins.opc)

    def i_logic_reg(self, ins):
        sf = ins.sf
        b = self.shifted(ins.rm, ins.shtype, ins.amount, sf)
        opc = ins.opc
        if opc in ("bic", "orn", "eon", "bics"):
            b = "(%s)~%s" % ("uint64_t" if sf else "uint32_t", b)
            opc = {"bic": "and", "orn": "orr", "eon": "eor", "bics": "ands"}[opc]
        self.logic(ins, self.X(ins.rn, sf), b, opc)

    def i_movz(self, ins):
        self.setX(ins.rd, ins.sf, hexu(ins.imm << ins.shift, ins.sf))

    def i_movn(self, ins):
        self.setX(ins.rd, ins.sf, hexu(~(ins.imm << ins.shift), ins.sf))

    def i_movk(self, ins):
        sf = ins.sf
        keep = hexu(~(0xFFFF << ins.shift), sf)
        self.setX(ins.rd, sf, "(%s & %s) | %s" % (self.X(ins.rd, sf), keep, hexu(ins.imm << ins.shift, sf)))

    def i_bfm(self, ins):
        sf = ins.sf
        w = 64 if sf else 32
        t = "uint64_t" if sf else "uint32_t"
        st = "int64_t" if sf else "int32_t"
        r, s = ins.immr, ins.imms
        src = self.X(ins.rn, sf)
        if s >= r:
            width = s - r + 1
            lsb = r
            if ins.kind == "ubfm":
                expr = "((%s >> %d) & %s)" % (src, lsb, hexu(mask(width), sf))
            elif ins.kind == "sbfm":
                expr = "((%s)((%s)(%s << %d) >> %d))" % (t, st, src, w - 1 - s, w - width)
            else:
                dst = self.X(ins.rd, sf)
                expr = "((%s & %s) | ((%s >> %d) & %s))" % (dst, hexu(~mask(width), sf), src, lsb,
                                                            hexu(mask(width), sf))
        else:
            width = s + 1
            lsb = (w - r) % w
            if ins.kind == "ubfm":
                expr = "((%s & %s) << %d)" % (src, hexu(mask(width), sf), lsb)
            elif ins.kind == "sbfm":
                expr = "((%s)(((%s)(%s << %d) >> %d)) << %d)" % (t, st, src, w - width, w - width, lsb)
            else:
                dst = self.X(ins.rd, sf)
                fm = mask(width) << lsb
                expr = "((%s & %s) | ((%s & %s) << %d))" % (dst, hexu(~fm, sf), src, hexu(mask(width), sf), lsb)
        self.setX(ins.rd, sf, "(%s)%s" % (t, expr))

    def i_extr(self, ins):
        sf = ins.sf
        w = 64 if sf else 32
        n, m = self.X(ins.rn, sf), self.X(ins.rm, sf)
        if ins.lsb == 0:
            self.setX(ins.rd, sf, m)
        else:
            self.setX(ins.rd, sf, "(%s >> %d) | (%s << %d)" % (m, ins.lsb, n, w - ins.lsb))

    # -- data processing (register) -----------------------------------------------------

    def i_csel(self, ins):
        sf = ins.sf
        t = "uint64_t" if sf else "uint32_t"
        n, m = self.X(ins.rn, sf), self.X(ins.rm, sf)
        alt = {"csel": m, "csinc": "(%s)(%s + 1)" % (t, m), "csinv": "(%s)~%s" % (t, m),
               "csneg": "(%s)-%s" % (t, m)}[ins.kind]
        self.setX(ins.rd, sf, "(%s) ? %s : %s" % (self.cond(ins, ins.cond), n, alt))

    def i_ccmp(self, ins):
        sf = ins.sf
        w = 64 if sf else 32
        a = self.X(ins.rn, sf)
        b = hexu(ins.imm, sf) if ins.is_imm else self.X(ins.rm, sf)
        c = self.cond(ins, ins.cond)
        kind = "add" if ins.cmn else "sub"
        self.uses_flags = True
        self.emit("nzcv = (%s) ? flags_%s%d(%s, %s) : %du;" % (c, kind, w, a, b, ins.nzcv))

    def i_dp2(self, ins):
        sf = ins.sf
        w = 64 if sf else 32
        n, m = self.X(ins.rn, sf), self.X(ins.rm, sf)
        k = ins.kind
        if k in ("udiv", "sdiv"):
            expr = "%s%d(%s, %s)" % (k, w, n, m)
        elif k == "lslv":
            expr = "%s << (%s & %d)" % (n, m, w - 1)
        elif k == "lsrv":
            expr = "%s >> (%s & %d)" % (n, m, w - 1)
        elif k == "asrv":
            expr = "(%s)((%s)%s >> (%s & %d))" % ("uint64_t" if sf else "uint32_t",
                                                 "int64_t" if sf else "int32_t", n, m, w - 1)
        else:
            expr = "ror%d(%s, (unsigned)(%s & %d))" % (w, n, m, w - 1)
        self.setX(ins.rd, sf, expr)

    def i_dp1(self, ins):
        sf = ins.sf
        w = 64 if sf else 32
        n = self.X(ins.rn, sf)
        k = ins.kind
        if k == "rev":
            expr = "__builtin_bswap%d(%s)" % (w, n)
        elif k == "rev16":
            expr = "rev16_%d(%s)" % (w, n)
        elif k == "rev32":
            expr = "rev32_64(%s)" % n
        else:
            expr = "%s%d(%s)" % (k, w, n)
        self.setX(ins.rd, sf, expr)

    def i_dp3(self, ins):
        sf = ins.sf
        k = ins.kind
        if k in ("madd", "msub"):
            n, m, a = self.X(ins.rn, sf), self.X(ins.rm, sf), self.X(ins.ra, sf)
            self.setX(ins.rd, sf, "%s %s %s * %s" % (a, "+" if k == "madd" else "-", n, m))
            return
        if k in ("smulh", "umulh"):
            self.setX(ins.rd, 1, "%s(%s, %s)" % ("smulh64" if k == "smulh" else "umulh64",
                                                self.X(ins.rn, 1), self.X(ins.rm, 1)))
            return
        if k[0] == "s":
            n = "(uint64_t)(int64_t)(int32_t)%s" % self.X(ins.rn, 0)
            m = "(uint64_t)(int64_t)(int32_t)%s" % self.X(ins.rm, 0)
        else:
            n = "(uint64_t)%s" % self.X(ins.rn, 0)
            m = "(uint64_t)%s" % self.X(ins.rm, 0)
        a = self.X(ins.ra, 1)
        self.setX(ins.rd, 1, "%s %s %s * %s" % (a, "+" if k.endswith("addl") else "-", n, m))

    def i_adc(self, ins):
        self.i_unknown(ins)

    def i_mrs(self, ins):
        self.i_unknown(ins)

    def i_msr(self, ins):
        self.i_unknown(ins)

    # -- loads and stores ---------------------------------------------------------------

    def load_expr(self, size, signed, fp, addr):
        if fp:
            return {1: "vset_u32(LD8(%s))", 2: "vset_u32(LD16(%s))", 4: "vset_u32(LD32(%s))",
                    8: "vset_u64(LD64(%s))", 16: "LD128(%s)"}[size] % addr
        raw = {1: "LD8(%s)", 2: "LD16(%s)", 4: "LD32(%s)", 8: "LD64(%s)"}[size] % addr
        if signed == 64:
            ct = {1: "int8_t", 2: "int16_t", 4: "int32_t"}[size]
            return "(uint64_t)(int64_t)(%s)%s" % (ct, raw)
        if signed == 32:
            ct = {1: "int8_t", 2: "int16_t"}[size]
            return "(uint32_t)(int32_t)(%s)%s" % (ct, raw)
        return raw

    def do_load(self, rt, size, signed, fp, addr):
        e = self.load_expr(size, signed, fp, addr)
        if fp:
            self.setV(rt, e)
        else:
            self.setX(rt, 1 if (size == 8 or signed == 64) else 0, e)

    def do_store(self, rt, size, fp, addr):
        if fp:
            v = self.V(rt)
            val = {1: "%s.b[0]", 2: "%s.h[0]", 4: "%s.s[0]", 8: "%s.d[0]", 16: "%s"}[size] % v
        else:
            val = self.X(rt, 1 if size == 8 else 0)
        self.emit("ST%d(%s, %s);" % (size * 8, addr, val))

    def slot_raw(self, sid, size):
        """A promoted slot's value as the raw load of `size` bytes would give it."""
        if size == 16:
            return "s%d_" % sid
        return "((uint%d_t)s%d_)" % (size * 8, sid)

    def slot_load_raw(self, el, size, addr):
        """The raw value of a load element (a promoted slot's local, or memory);
        MINA_GEN_PROMOTE_CHECK: the local checked against memory first."""
        if el is None or el[0] != "L" or not el[2]:
            return None
        raw = self.slot_raw(el[1], size)
        if self.promo_check:
            if size == 16:
                self.emit("{ V128 k_ = LD128(%s); if (memcmp(&k_, &%s, 16)) rt_promo_bad(c, 0x%xu, %d); }"
                          % (addr, raw, rel(self.cur.addr), el[1]))
            else:
                self.emit("if (LD%d(%s) != %s) rt_promo_bad(c, 0x%xu, %d);"
                          % (size * 8, addr, raw, rel(self.cur.addr), el[1]))
        return raw

    def slot_store(self, el, rt, size, fp):
        if el is None or el[0] != "S":
            return
        if fp:
            v = self.V(rt)
            val = {1: "%s.b[0]", 2: "%s.h[0]", 4: "%s.s[0]", 8: "%s.d[0]", 16: "%s"}[size] % v
        else:
            val = self.X(rt, 1 if size == 8 else 0)
        if size == 16:
            self.emit("s%d_ = %s;" % (el[1], val))
        else:
            self.emit("s%d_ = (uint%d_t)(%s);" % (el[1], size * 8, val))

    def load_expr_from(self, size, signed, fp, raw):
        """load_expr with a raw value instead of a memory read."""
        if fp:
            return {1: "vset_u32(%s)", 2: "vset_u32(%s)", 4: "vset_u32(%s)",
                    8: "vset_u64(%s)", 16: "%s"}[size] % raw
        if signed == 64:
            ct = {1: "int8_t", 2: "int16_t", 4: "int32_t"}[size]
            return "(uint64_t)(int64_t)(%s)%s" % (ct, raw)
        if signed == 32:
            ct = {1: "int8_t", 2: "int16_t"}[size]
            return "(uint32_t)(int32_t)(%s)%s" % (ct, raw)
        return raw

    def i_ldst(self, ins):
        addr, wb = self.ea(ins)
        if ins.addr in self.elide:
            if wb:
                self.setX(wb[0], 1, wb[1])
            return
        el = self.promo.get(ins.addr, [None])[0]
        if wb:
            self.emit("{ uint64_t ea_ = %s;" % addr)
            addr = "ea_"
        if ins.load:
            raw = self.slot_load_raw(el, ins.size, addr)
            if raw is None:
                self.do_load(ins.rt, ins.size, ins.signed, ins.fp, addr)
            else:
                e = self.load_expr_from(ins.size, ins.signed, ins.fp, raw)
                if ins.fp:
                    self.setV(ins.rt, e)
                else:
                    self.setX(ins.rt, 1 if (ins.size == 8 or ins.signed == 64) else 0, e)
        else:
            self.do_store(ins.rt, ins.size, ins.fp, addr)
            self.slot_store(el, ins.rt, ins.size, ins.fp)
        if wb:
            self.setX(wb[0], 1, wb[1])
            self.emit("}")

    def i_ldstp(self, ins):
        addr, wb = self.ea(ins)
        if ins.addr in self.elide:
            if wb:
                self.setX(wb[0], 1, wb[1])
            return
        self.emit("{ uint64_t ea_ = %s;" % addr)
        a2 = "ea_ + %d" % ins.size
        els = self.promo.get(ins.addr, [None, None])
        if ins.load:
            signed = 64 if ins.signed else 0
            r1 = self.slot_load_raw(els[0], ins.size, "ea_")
            r2 = self.slot_load_raw(els[1], ins.size, "(%s)" % a2)
            # load both before writing, in case rt aliases the base
            if not ins.fp:
                sf = 1 if (ins.size == 8 or signed) else 0
                e1 = self.load_expr(ins.size, signed, False, "ea_") if r1 is None else \
                    self.load_expr_from(ins.size, signed, False, r1)
                e2 = self.load_expr(ins.size, signed, False, "(%s)" % a2) if r2 is None else \
                    self.load_expr_from(ins.size, signed, False, r2)
                self.emit("uint64_t l1_ = %s, l2_ = %s;" % (e1, e2))
                if wb:
                    self.setX(wb[0], 1, wb[1])
                self.setX(ins.rt, sf, "l1_")
                self.setX(ins.rt2, sf, "l2_")
                self.emit("}")
                return
            if r1 is None:
                self.do_load(ins.rt, ins.size, 0, True, "ea_")
            else:
                self.setV(ins.rt, self.load_expr_from(ins.size, 0, True, r1))
            if r2 is None:
                self.do_load(ins.rt2, ins.size, 0, True, "(%s)" % a2)
            else:
                self.setV(ins.rt2, self.load_expr_from(ins.size, 0, True, r2))
        else:
            self.do_store(ins.rt, ins.size, ins.fp, "ea_")
            self.do_store(ins.rt2, ins.size, ins.fp, "(%s)" % a2)
            self.slot_store(els[0], ins.rt, ins.size, ins.fp)
            self.slot_store(els[1], ins.rt2, ins.size, ins.fp)
        if wb:
            self.setX(wb[0], 1, wb[1])
        self.emit("}")

    def i_ldr_lit(self, ins):
        self.do_load(ins.rt, ins.size, 64 if ins.signed else 0, ins.fp, "0x%xull" % rel(ins.target))

    def i_ldar(self, ins):
        t = {1: "uint8_t", 2: "uint16_t", 4: "uint32_t", 8: "uint64_t"}[ins.size]
        self.setX(ins.rt, 1 if ins.size == 8 else 0, "AT_LOAD(%s, GA(%s))" % (t, self.X(ins.rn, 1)))

    def i_stlr(self, ins):
        t = {1: "uint8_t", 2: "uint16_t", 4: "uint32_t", 8: "uint64_t"}[ins.size]
        self.emit("AT_STORE(%s, GA(%s), %s);" % (t, self.X(ins.rn, 1), self.X(ins.rt, 1 if ins.size == 8 else 0)))

    def i_cas(self, ins):
        n = ins.size * 8
        t = "uint%d_t" % n
        sf = 1 if ins.size == 8 else 0
        self.emit("{ %s old_ = rt_cas%d(GA(%s), (%s)%s, (%s)%s);" % (
            t, n, self.X(ins.rn, 1), t, self.X(ins.rs, sf), t, self.X(ins.rt, sf)))
        self.setX(ins.rs, sf, "old_")
        self.emit("}")

    def i_ldop(self, ins):
        n = ins.size * 8
        t = "uint%d_t" % n
        sf = 1 if ins.size == 8 else 0
        if ins.kind in ("smax", "smin", "umax", "umin") and n < 32:
            self.i_unknown(ins)
            return
        self.emit("{ %s old_ = rt_%s%d(GA(%s), (%s)%s);" % (
            t, "swp" if ins.kind == "swp" else "ld" + ins.kind, n, self.X(ins.rn, 1), t, self.X(ins.rs, sf)))
        self.setX(ins.rt, sf, "old_")
        self.emit("}")

    def i_ldxr(self, ins):
        self.i_unknown(ins)

    def i_stxr(self, ins):
        self.i_unknown(ins)

    # -- scalar floating point ----------------------------------------------------------

    def i_fmov_gen(self, ins):
        if ins.to_fp:
            if ins.top:
                v = self.V(ins.rd)
                self.wv.add(ins.rd)
                self.emit("%s.d[1] = %s;" % (v, self.X(ins.rn, 1)))
            elif ins.ft == 64:
                self.setV(ins.rd, "vset_u64(%s)" % self.X(ins.rn, 1))
            elif ins.ft == 32:
                self.setV(ins.rd, "vset_u32(%s)" % self.X(ins.rn, 0))
            else:
                self.setV(ins.rd, "vset_u32((uint16_t)%s)" % self.X(ins.rn, 0))
            return
        v = self.V(ins.rn)
        if ins.top:
            self.setX(ins.rd, 1, "%s.d[1]" % v)
        elif ins.ft == 64:
            self.setX(ins.rd, 1, "%s.d[0]" % v)
        elif ins.ft == 32:
            self.setX(ins.rd, 0, "%s.s[0]" % v)
        else:
            self.setX(ins.rd, ins.sf, "%s.h[0]" % v)

    def i_fmov_imm(self, ins):
        if ins.ft == 32:
            self.setV(ins.rd, "vset_u32(0x%08xu) /* %r */" % (struct.unpack("<I", struct.pack("<f", ins.value))[0], ins.value))
        elif ins.ft == 64:
            self.setV(ins.rd, "vset_u64(0x%016xull) /* %r */" % (struct.unpack("<Q", struct.pack("<d", ins.value))[0], ins.value))
        else:
            self.setF(ins.rd, 16, "%r" % ins.value)

    def i_fp1(self, ins):
        ft, k = ins.ft, ins.kind
        if k == "fmov":
            v = self.V(ins.rn)
            self.setV(ins.rd, {32: "vset_u32(%s.s[0])", 64: "vset_u64(%s.d[0])", 16: "vset_u32(%s.h[0])"}[ft] % v)
            return
        a = self.F(ins.rn, ft)
        suf = "f32" if ft != 64 else "f64"
        fsuf = "f" if ft != 64 else ""
        expr = {
            "fabs": "fabs_%s(%s)" % (suf, a), "fneg": "fneg_%s(%s)" % (suf, a),
            "fsqrt": "sqrt%s(%s)" % (fsuf, a), "frintn": "rint%s(%s)" % (fsuf, a),
            "frintp": "ceil%s(%s)" % (fsuf, a), "frintm": "floor%s(%s)" % (fsuf, a),
            "frintz": "trunc%s(%s)" % (fsuf, a), "frinta": "round%s(%s)" % (fsuf, a),
            "frintx": "rint%s(%s)" % (fsuf, a), "frinti": "nearbyint%s(%s)" % (fsuf, a),
        }[k]
        self.setF(ins.rd, ft, expr)

    def i_fcvt(self, ins):
        a = self.F(ins.rn, ins.ft)
        cast = {32: "(float)", 64: "(double)", 16: "(float)"}[ins.to]
        self.setF(ins.rd, ins.to, "%s%s" % (cast, a))

    def i_fp2(self, ins):
        ft, k = ins.ft, ins.kind
        a, b = self.F(ins.rn, ft), self.F(ins.rm, ft)
        suf = "f32" if ft != 64 else "f64"
        expr = {
            "fadd": "%s + %s" % (a, b), "fsub": "%s - %s" % (a, b), "fmul": "%s * %s" % (a, b),
            "fdiv": "%s / %s" % (a, b), "fnmul": "fneg_%s(%s * %s)" % (suf, a, b),
            "fmax": "fmax_%s(%s, %s)" % (suf, a, b), "fmin": "fmin_%s(%s, %s)" % (suf, a, b),
            "fmaxnm": "fmaxnm_%s(%s, %s)" % (suf, a, b), "fminnm": "fminnm_%s(%s, %s)" % (suf, a, b),
        }[k]
        if ft == 16:
            expr = "(float)(%s)" % expr
        self.setF(ins.rd, ft, expr)

    def i_fp3(self, ins):
        ft = ins.ft
        n, m, a = self.F(ins.rn, ft), self.F(ins.rm, ft), self.F(ins.ra, ft)
        fma = "FMA_F64" if ft == 64 else "FMA_F32"
        neg = "fneg_f64" if ft == 64 else "fneg_f32"
        expr = {
            "fmadd": "%s(%s, %s, %s)" % (fma, n, m, a),
            "fmsub": "%s(%s(%s), %s, %s)" % (fma, neg, n, m, a),
            "fnmadd": "%s(%s(%s), %s, %s(%s))" % (fma, neg, n, m, neg, a),
            "fnmsub": "%s(%s, %s, %s(%s))" % (fma, n, m, neg, a),
        }[ins.kind]
        self.setF(ins.rd, ft, expr)

    def i_fcmp(self, ins):
        a = self.F(ins.rn, ins.ft)
        b = "0.0" if ins.zero else self.F(ins.rm, ins.ft)
        if ins.ft == 32 and ins.zero:
            self.set_flags(ins, ("fcmpz", 32), "%s.s[0]" % self.V(ins.rn), None)
            return
        if ins.ft == 32:     # exact as float: no conversions to double
            b = "0.0f" if ins.zero else b
            self.set_flags(ins, ("fcmp", 32), a, b)
        else:
            self.set_flags(ins, ("fcmp", 0), "(double)%s" % a, "(double)%s" % b)

    def i_fccmp(self, ins):
        a, b = self.F(ins.rn, ins.ft), self.F(ins.rm, ins.ft)
        c = self.cond(ins, ins.cond)
        self.emit("nzcv = (%s) ? flags_fcmp(%s, %s) : %du;" % (c, a, b, ins.nzcv))

    def i_fcsel(self, ins):
        c = self.cond(ins, ins.cond)
        n, m = self.V(ins.rn), self.V(ins.rm)
        if ins.ft == 64:
            self.setV(ins.rd, "vset_u64((%s) ? %s.d[0] : %s.d[0])" % (c, n, m))
        elif ins.ft == 32:
            self.setV(ins.rd, "vset_u32((%s) ? %s.s[0] : %s.s[0])" % (c, n, m))
        else:
            self.setV(ins.rd, "vset_u32((%s) ? %s.h[0] : %s.h[0])" % (c, n, m))

    def i_cvtf(self, ins):
        if ins.sf:
            src = "(int64_t)%s" % self.X(ins.rn, 1) if ins.signed else self.X(ins.rn, 1)
        else:
            src = "(int32_t)%s" % self.X(ins.rn, 0) if ins.signed else self.X(ins.rn, 0)
        if ins.ft == 64:
            expr = "(double)%s" % src
            if ins.fbits:
                expr = "(%s / %r)" % (expr, float(1 << ins.fbits))
        else:
            if ins.fbits:
                expr = "(float)((double)%s / %r)" % (src, float(1 << ins.fbits))
            else:
                expr = "(float)%s" % src
        self.setF(ins.rd, ins.ft, expr)

    def i_fcvti(self, ins):
        a = "(double)%s" % self.F(ins.rn, ins.ft)
        if ins.fbits:
            a = "(%s * %r)" % (a, float(1 << ins.fbits))
        if ins.sf:
            fn = "cvt_s64" if ins.signed else "cvt_u64"
            self.setX(ins.rd, 1, "(uint64_t)%s(%s, '%s')" % (fn, a, ins.rmode))
        else:
            fn = "cvt_s32" if ins.signed else "cvt_u32"
            self.setX(ins.rd, 0, "(uint32_t)%s(%s, '%s')" % (fn, a, ins.rmode))

    # -- Advanced SIMD ------------------------------------------------------------------

    CAT = {}

    def i_vec(self, ins):
        name = ins.name
        es = ins.esize
        q = ins.q
        lanes = 1 if ins.scalar else (64 << q) // es
        cat = VEC_CAT.get(name)
        d = ins.rd
        if cat == "bin":
            self.setV(d, "vop_%s(%s, %s, %d, %d)" % (name, self.V(ins.rn), self.V(ins.rm), es, lanes))
        elif cat == "sel":
            self.setV(d, "vop_%s(%s, %s, %s, %d)" % (name, self.V(d), self.V(ins.rn), self.V(ins.rm), 2 if q else 1))
        elif cat == "acc":
            self.setV(d, "vop_%s(%s, %s, %s, %d, %d)" % (name, self.V(d), self.V(ins.rn), self.V(ins.rm), es, lanes))
        elif cat == "un":
            self.setV(d, "vop_%s(%s, %d, %d)" % (name, self.V(ins.rn), es, lanes))
        elif cat == "shift":
            self.setV(d, "vop_%s(%s, %d, %d, %d)" % (name, self.V(ins.rn), ins.shift, es, lanes))
        elif cat == "shacc":
            self.setV(d, "vop_%s(%s, %s, %d, %d, %d)" % (name, self.V(d), self.V(ins.rn), ins.shift, es, lanes))
        elif cat == "widen":
            self.setV(d, "vop_%s(%s, %d, %d, %d)" % (name, self.V(ins.rn), ins.shift, es, ins.part))
        elif cat == "shll":
            self.setV(d, "vop_shll(%s, %d, %d)" % (self.V(ins.rn), es, ins.part))
        elif cat == "narrow":
            self.setV(d, "vop_shrn(%s, %s, %d, %d, %d)" % (self.V(d), self.V(ins.rn),
                                                        ins.f.get("shift", 0), es, ins.part))
        elif cat == "fcvtl":
            self.setV(d, "vop_fcvtl(%s, %d, %d)" % (self.V(ins.rn), es, q))
        elif cat == "fcvtn":
            self.setV(d, "vop_fcvtn(%s, %s, %d, %d)" % (self.V(d), self.V(ins.rn), es, q))
        elif cat == "long":
            self.setV(d, "vop_%s(%s, %s, %d, %d)" % (name, self.V(ins.rn), self.V(ins.rm), es, ins.part))
        elif cat == "across":
            self.setV(d, "vop_%s(%s, %d, %d)" % (name, self.V(ins.rn), es, (64 << q) // es))
        elif cat == "pairscalar":
            self.setV(d, "vop_%s(%s, %d)" % (name, self.V(ins.rn), es))
        elif cat == "elem":
            self.setV(d, "vop_%s(%s, %s, %d, %d, %d)" % (name, self.V(ins.rn), self.V(ins.rm), ins.idx, es, lanes))
        elif cat == "elemacc":
            self.setV(d, "vop_%s(%s, %s, %s, %d, %d, %d)" % (name, self.V(d), self.V(ins.rn), self.V(ins.rm),
                                                          ins.idx, es, lanes))
        elif name == "dup_elem":
            self.setV(d, "vop_dup_elem(%s, %d, %d, %d)" % (self.V(ins.rn), ins.idx, es, lanes))
        elif name == "dup_gen":
            self.setV(d, "vop_dup_gen(%s, %d, %d)" % (self.X(ins.rn, 1), es, lanes))
        elif name == "ins_gen":
            self.setV(d, "vop_ins_gen(%s, %s, %d, %d)" % (self.V(d), self.X(ins.rn, 1), ins.idx, es))
        elif name == "ins_elem":
            self.setV(d, "vop_ins_elem(%s, %s, %d, %d, %d)" % (self.V(d), self.V(ins.rn), ins.idx, ins.idx2, es))
        elif name == "umov":
            self.setX(d, 1 if es == 64 else 0, "vget(%s, %d, %d)" % (self.V(ins.rn), es, ins.idx))
        elif name == "smov":
            if q:
                self.setX(d, 1, "(uint64_t)vgets(%s, %d, %d)" % (self.V(ins.rn), es, ins.idx))
            else:
                self.setX(d, 0, "(uint32_t)vgets(%s, %d, %d)" % (self.V(ins.rn), es, ins.idx))
        elif name == "movi":
            self.setV(d, "vop_movi(0x%xull, %d)" % (ins.imm & mask(64), q))
        elif name in ("orr_imm", "bic_imm"):
            self.setV(d, "vop_%s(%s, 0x%xull, %d)" % (name, self.V(d), ins.imm & mask(64), q))
        elif name == "ext":
            self.setV(d, "vop_ext(%s, %s, %d, %d)" % (self.V(ins.rn), self.V(ins.rm), ins.imm, q))
        elif name in ("tbl", "tbx"):
            regs = ", ".join(self.V((ins.rn + k) % 32) for k in range(ins.imm))
            self.emit("{ const V128 t_[%d] = { %s };" % (ins.imm, regs))
            self.setV(d, "vop_tbl(t_, %d, %s, %s, %d, %d)" % (ins.imm, self.V(ins.rm), self.V(d), q,
                                                            1 if name == "tbx" else 0))
            self.emit("}")
        else:
            self.i_unknown(Insn_like(ins, "vec:" + name))

    def vbase(self, ins):
        return self.X(ins.rn, 1)

    def vpost(self, ins):
        if not ins.post:
            return
        if ins.rm == 31:
            self.setX(ins.rn, 1, "%s + %d" % (self.X(ins.rn, 1), ins.total))
        else:
            self.setX(ins.rn, 1, "%s + %s" % (self.X(ins.rn, 1), self.X(ins.rm, 1)))

    def i_vldst_multi(self, ins):
        es, q = ins.esize, ins.q
        lanes = (64 << q) // es
        nb = es // 8
        regs = [(ins.rt + k) % 32 for k in range(ins.nregs)]
        self.emit("{ uint64_t ea_ = %s;" % self.vbase(ins))
        if ins.selem == 1:
            step = 16 if q else 8
            for k, r in enumerate(regs):
                a = "ea_ + %d" % (k * step)
                if ins.load:
                    self.setV(r, "LD128(%s)" % a if q else "vset_u64(LD64(%s))" % a)
                else:
                    if q:
                        self.emit("ST128(%s, %s);" % (a, self.V(r)))
                    else:
                        self.emit("ST64(%s, %s.d[0]);" % (a, self.V(r)))
        else:
            s = ins.selem
            if ins.load:
                self.emit("V128 t_[4] = { vzero(), vzero(), vzero(), vzero() };")
                self.emit("for (int e_ = 0; e_ < %d; e_++) for (int r_ = 0; r_ < %d; r_++) "
                          "vput(&t_[r_], %d, e_, LD%d(ea_ + (uint64_t)((e_ * %d + r_) * %d)));"
                          % (lanes, s, es, es, s, nb))
                for k, r in enumerate(regs):
                    self.setV(r, "t_[%d]" % k)
            else:
                self.emit("const V128 t_[4] = { %s };" % ", ".join(
                    [self.V(r) for r in regs] + ["vzero()"] * (4 - len(regs))))
                self.emit("for (int e_ = 0; e_ < %d; e_++) for (int r_ = 0; r_ < %d; r_++) "
                          "ST%d(ea_ + (uint64_t)((e_ * %d + r_) * %d), vget(t_[r_], %d, e_));"
                          % (lanes, s, es, s, nb, es))
        self.vpost(ins)
        self.emit("}")

    def i_vld_rep(self, ins):
        es, q = ins.esize, ins.q
        lanes = (64 << q) // es
        nb = es // 8
        self.emit("{ uint64_t ea_ = %s;" % self.vbase(ins))
        for k in range(ins.selem):
            r = (ins.rt + k) % 32
            self.setV(r, "vop_dup_gen(LD%d(ea_ + %d), %d, %d)" % (es, k * nb, es, lanes))
        self.vpost(ins)
        self.emit("}")

    def i_vldst_one(self, ins):
        es = ins.esize
        nb = es // 8
        self.emit("{ uint64_t ea_ = %s;" % self.vbase(ins))
        for k in range(ins.selem):
            r = (ins.rt + k) % 32
            a = "ea_ + %d" % (k * nb)
            if ins.load:
                self.setV(r, "vop_ins_gen(%s, LD%d(%s), %d, %d)" % (self.V(r), es, a, ins.idx, es))
            else:
                self.emit("ST%d(%s, vget(%s, %d, %d));" % (es, a, self.V(r), es, ins.idx))
        self.vpost(ins)
        self.emit("}")


class Insn_like:
    def __init__(self, ins, op):
        self.addr, self.op, self.word = ins.addr, op, ins.word


VEC_CAT = {}
for _n in ("add sub mul and orr eor bic orn cmeq cmtst cmhi cmhs cmgt cmge umax umin smax smin "
           "uhadd shadd uabd sabd ushl sshl addp zip1 zip2 uzp1 uzp2 trn1 trn2 "
           "fadd fsub fmul fdiv fmax fmin fmaxnm fminnm fabd fmulx fcmeq fcmge fcmgt facge facgt "
           "faddp frecps frsqrts").split():
    VEC_CAT[_n] = "bin"
for _n in "bsl bit bif".split():
    VEC_CAT[_n] = "sel"
for _n in "mla mls fmla fmls".split():
    VEC_CAT[_n] = "acc"
for _n in ("not neg abs cmeqz cmgtz cmgez cmltz cmlez cnt clz rbit rev64 rev32 rev16 "
           "fneg fabs fsqrt frintm frintp frintz frinta frintn frintx frinti frecpe frsqrte "
           "fcmeqz fcmgez fcmgtz fcmlez fcmltz scvtf ucvtf fcvtzs fcvtzu fcvtns fcvtnu fcvtms fcvtmu "
           "fcvtps fcvtpu fcvtas fcvtau").split():
    VEC_CAT[_n] = "un"
for _n in "shl ushr sshr scvtf_fx ucvtf_fx fcvtzs_fx fcvtzu_fx".split():
    VEC_CAT[_n] = "shift"
for _n in "usra ssra sli sri".split():
    VEC_CAT[_n] = "shacc"
for _n in "ushll sshll".split():
    VEC_CAT[_n] = "widen"
VEC_CAT["shll"] = "shll"
VEC_CAT["shrn"] = "narrow"
VEC_CAT["xtn"] = "narrow"
VEC_CAT["fcvtl"] = "fcvtl"
VEC_CAT["fcvtn"] = "fcvtn"
for _n in "umull smull uaddl saddl usubl ssubl uaddw saddw usubw ssubw".split():
    VEC_CAT[_n] = "long"
for _n in "addv uaddlv saddlv umaxv uminv smaxv sminv fmaxv fminv fmaxnmv fminnmv".split():
    VEC_CAT[_n] = "across"
for _n in "faddp_scalar addp_scalar fmaxp_scalar fminp_scalar fmaxnmp_scalar fminnmp_scalar".split():
    VEC_CAT[_n] = "pairscalar"
for _n in "fmul_elem fmulx_elem mul_elem".split():
    VEC_CAT[_n] = "elem"
for _n in "fmla_elem fmls_elem mla_elem".split():
    VEC_CAT[_n] = "elemacc"


# ---------------------------------------------------------------------------
# Output


def native_ident(name):
    """C identifier of the native that replaces guest function `name`."""
    n = name[1:] if name.startswith("_") else name
    return "nat_" + "".join(ch if ch.isalnum() or ch == "_" else "_" for ch in n)


def temperature(prog, start, natives, hot):
    """Attribute of a function's prototype: run in the profiles (runtime/hot.txt) or not.
    GCC compiles the cold ones for size and puts them apart, so the code that runs lies
    together: the Vita has 32 KB of instruction cache and fetches from 40 MB of text."""
    if hot is None:
        return ""
    return " RT_HOT" if cname(start) in hot or prog.names.get(start) in natives else " RT_COLD"


MEMTRACE = []   # (substring of a mangled name, kind)
# --hooks (runtime/hooks.txt): a native called inside a recompiled function, before the instruction
# at an address: "ADDR NAME TARGET [ARG...]" emits there
#     if (NAME(c, ARG..., sp)) goto <TARGET's label>;
# (ARGs: the function's own registers, e.g. x19). NAME returns 0 to let the game's code go on from
# ADDR, else it has done the work up to TARGET (a label of the same function) itself.
HOOKS = {}
# "storewatch ADDR" lines of the same file: every store of the function starting at ADDR also calls
# ovg_note (recomp.h: the stores into PhysicsManager's slot pools, for Overlap's grid)
STOREWATCH = set()


def memtrace_kind(name):
    if not name:
        return None
    for pat, kind in MEMTRACE:
        if pat in name:
            return kind
    return None


def gen_function(prog, start, end, natives=(), timed=None, timed_calls=(), profile_index=None, hot=None):
    fn = Func(prog, start, end)
    fn.analyze()
    code = Lower(fn).run()
    name = prog.names.get(start)
    if name in natives:
        # prototypes here, not in funcs.h: changing the natives must not touch every file
        temp = "" if hot is None else " RT_HOT" if cname(start) + "_orig" in hot else " RT_COLD"
        code = code.replace("void %s(Ctx *c)" % cname(start), "void %s_orig(Ctx *c)%s;\nvoid %s(Ctx *c);\nvoid %s_orig(Ctx *c)"
                            % (cname(start), temp, native_ident(name), cname(start)), 1)
        if name.startswith("__ZN"):
            # a game function made native: MINA_NO_NATIVES=1 runs the recompiled one
            # (MINA_NO_NATIVES=1: all of them; =a,b: those whose names contain a or b)
            code += ("int rt_native_off(const char *name);\n"
                     "void %s(Ctx *c)\n{\n    static int off_ = -1;\n"
                     "    if (off_ < 0)\n        off_ = rt_native_off(\"%s\");\n"
                     "    if (off_)\n        %s_orig(c);\n    else\n        %s(c);\n}\n"
                     % (cname(start), name, cname(start), native_ident(name)))
        else:
            code += "void %s(Ctx *c) { %s(c); }\n" % (cname(start), native_ident(name))
    if start in STOREWATCH:
        # its stores noted (ovg_note) as well as made
        sizes = (8, 16, 32, 64, 128)
        pre = "".join('#pragma push_macro("ST%d")\n#undef ST%d\n' % (z, z) for z in sizes)
        pre += "".join("#define ST%d(a, v) do { const uint64_t sa_ = (a); rt_st%d(GA(sa_), (v)); ovg_note((uint32_t)sa_, %d); } while (0)\n"
                       % (z, z, z // 8) for z in sizes)
        post = "".join('#pragma pop_macro("ST%d")\n' % z for z in sizes)
        code = pre + code + post
    mt = memtrace_kind(name)
    if mt is not None:
        # --memtrace: the call is a segment of the game thread's memory trace (kind 0), or
        # a frame's start (1) (runtime/src/memtrace.c)
        code = code.replace("void %s(Ctx *c)" % cname(start), "static void %s_mt(Ctx *c)%s;\nstatic void %s_mt(Ctx *c)"
                            % (cname(start), temperature(prog, start, natives, hot), cname(start)))
        code += ("void %s(Ctx *c) { mt_enter(0x%xu, %d, c->x[0], c->sp); %s_mt(c); mt_leave(%d); }\n"
                 % (cname(start), start - ORIG_BASE, mt, cname(start), mt))
    if name in timed_calls:
        # --timed "*name": its indirect calls timed, by target (MINA_FPS logs the biggest)
        code = code.replace("RT_CALL_IC(c, t_, ic_);",
                            "{ const uint64_t p0_ = rt_now_ns(); RT_CALL_IC(c, t_, ic_); rt_icall_add(t_, p0_); }")
    if profile_index is not None:
        # --profile: the function records its index in c->cur_fn while it runs
        # (with what it calls until they record theirs): a sampling thread
        # reads it (runtime/src/profile.c)
        k = profile_index[start]
        code = code.replace("void %s(Ctx *c)" % cname(start), "static void %s_pf(Ctx *c)%s;\nstatic void %s_pf(Ctx *c)"
                            % (cname(start), temperature(prog, start, natives, hot), cname(start)))
        # (and, on the thread whose Ctx is g_cp_ctx, its instructions with and without its callees:
        # cp_call, runtime/src/profile.c, the call profile of a native's window)
        code += ("void %s(Ctx *c) { const uint32_t pf_ = c->cur_fn; c->cur_fn = %du; "
                 "if (__builtin_expect(c == g_cp_ctx, 0)) cp_call(c, %du, %s_pf); else %s_pf(c); c->cur_fn = pf_; }\n"
                 % (cname(start), k, k, cname(start), cname(start)))
    if timed and name in timed:
        # --timed: its time (with what it calls) and calls, counted in g_timed (MINA_FPS logs them)
        k = timed.index(name)
        code = code.replace("void %s(Ctx *c)" % cname(start), "void %s_timed(Ctx *c)" % cname(start))
        code += ("void %s(Ctx *c) { uint64_t t0 = rt_now_ns(); %s_timed(c); rt_timed_add(%d, t0); }\n"
                 % (cname(start), cname(start), k))
    return code


CS_MARK = re.compile(r"/\*CS:([0-9a-f]+)\*/ ?([^\n]*)")
CS_STORE = re.compile(r"c->(x|v)\[(\d+)\] = [xv]\d+;\s*")


def filter_call_stores(prog, natives, texts):
    """At a direct call to a recompiled function, only the argument registers it
    reads from the context are stored: those it loads at its entry, and those
    it passes through untouched to what it calls (a fixed point over the call
    graph; an indirect or native callee reads them all)."""
    allr = frozenset(["x%d" % r for r in ARG_X] + ["v%d" % r for r in ARG_V])
    ctx = {}
    for f, e in prog.ctx_entry.items():
        ctx[f] = allr if e is None or prog.ctx_sites.get(f, ()) is None else (e & allr)

    def reads(callee):
        if callee is None or prog.names.get(callee) in natives or callee not in ctx:
            return allr
        return ctx[callee]
    changed = True
    while changed:
        changed = False
        for f, sites in prog.ctx_sites.items():
            if sites is None or f not in ctx or ctx[f] == allr:
                continue
            cur = ctx[f]
            for callee, through in sites:
                cur = cur | (through & reads(callee))
            if cur != ctx[f]:
                ctx[f] = cur
                changed = True
    kept = dropped = 0

    def fix(m):
        nonlocal kept, dropped
        r = reads(int(m.group(1), 16))

        def one(s):
            nonlocal kept, dropped
            reg = s.group(1) + s.group(2)
            if reg in r:
                kept += 1
                return s.group(0)
            dropped += 1
            return ""
        return CS_STORE.sub(one, m.group(2))
    out = [(p, CS_MARK.sub(fix, t)) for p, t in texts]
    print("call-site stores: %d kept, %d dropped (the callee does not read them)" % (kept, dropped))
    return out


def write_tables(prog, out):
    m = prog.m
    lines = ['#include "recomp.h"', '#include "funcs.h"', ""]
    lines.append("const GuestFunc g_guest_funcs[] = {")
    for a, _ in sorted(prog.funcs):
        lines.append("    { 0x%xu, %s }," % (rel(a), cname(a)))
    lines.append("};")
    lines.append("const uint32_t g_guest_func_count = %d;" % len(prog.funcs))
    lines.append("const char *const g_guest_func_names[] = {")
    for a, _ in sorted(prog.funcs):
        lines.append('    "%s",' % prog.names.get(a, "sub_%x" % a))
    lines.append("};")
    lines.append("")
    lines.append("const char *const g_import_names[] = {")
    for n in prog.import_names:
        lines.append('    "%s",' % n)
    lines.append("};")
    lines.append("const uint32_t g_import_count = %d;" % len(prog.import_names))
    lines.append("")
    # the part of ycAudio::Mixer::s_sources the smaller rings leave untouched
    src = next(sy.value for sy in m.symbols if sy.name == "__ZN7ycAudio5Mixer9s_sourcesE")
    if _patched != set(PATCH_HI16):
        raise SystemExit("patches not applied: %s" % ", ".join("%#x" % a for a in set(PATCH_HI16) - _patched))
    lines.append("/* untouched part of ycAudio::Mixer::s_sources (rings of %#x bytes, not 0x40000) */" % AUDIO_RING)
    lines.append("const uint32_t g_spare_lo = 0x%xu, g_spare_hi = 0x%xu;" %
                 (rel(src + 0xc00 + 256 * _STRIDE), rel(src + 0xc00 + 256 * _OLD_STRIDE)))
    lines.append("")
    # the game's own machine code: never read (the recompiled C runs instead), so
    # the Vita needs no memory for it (whole 16 KiB pages inside __text)
    lines.append("/* __text, whole 16 KiB pages: the arm64 code, never read at run time */")
    lines.append("const uint32_t g_text_lo = 0x%xu, g_text_hi = 0x%xu;" %
                 ((rel(prog.text.addr) + 0x3fff) & ~0x3fff, rel(prog.text.end) & ~0x3fff))
    lines.append("")
    lines.append("/* bind: slot (guest address) receives import + addend */")
    lines.append("const GuestBind g_binds[] = {")
    for b in m.binds:
        lines.append("    { 0x%xu, %d, %d }," % (rel(b.addr), prog.import_index[b.name], b.addend))
    lines.append("};")
    lines.append("const uint32_t g_bind_count = %d;" % len(m.binds))
    lines.append("")
    lines.append("/* rebase: 64-bit pointers to move from 0x1_0000_0000 to the guest image base */")
    lines.append("const uint32_t g_rebases[] = {")
    rb = sorted(rel(a) for a in m.rebases)
    for k in range(0, len(rb), 8):
        lines.append("    " + ", ".join("0x%xu" % a for a in rb[k:k + 8]) + ",")
    lines.append("};")
    lines.append("const uint32_t g_rebase_count = %d;" % len(rb))
    lines.append("")
    lines.append("/* stubs (for code that takes their address) */")
    lines.append("const GuestStub g_stubs[] = {")
    for a, i in sorted(prog.stub_import.items()):
        lines.append("    { 0x%xu, %d }," % (rel(a), i))
    lines.append("};")
    lines.append("const uint32_t g_stub_count = %d;" % len(prog.stub_import))
    lines.append("")
    segs = []
    for s in m.segments:
        if s.name == "__PAGEZERO" or s.name == "__LINKEDIT":
            continue
        segs.append(s)
    lines.append("/* segments: guest address, size, file offset (in the arm64 slice), file size */")
    lines.append("const GuestSegment g_segments[] = {")
    for s in segs:
        lines.append("    { 0x%xu, 0x%xu, 0x%xu, 0x%xu }, /* %s */" % (rel(s.vmaddr), s.vmsize, s.fileoff, s.filesize, s.name))
    lines.append("};")
    lines.append("const uint32_t g_segment_count = %d;" % len(segs))
    tdata = m.section("__DATA", "__thread_data")
    tbss = m.section("__DATA", "__thread_bss")
    tvars = m.section("__DATA", "__thread_vars")
    tlo = min(s.addr for s in (tdata, tbss) if s) if (tdata or tbss) else 0
    thi = max(s.end for s in (tdata, tbss) if s) if (tdata or tbss) else 0
    lines.append("")
    lines.append("/* thread-local template and descriptors */")
    lines.append("const uint32_t g_tls_template = 0x%xu, g_tls_size = 0x%xu;" % (rel(tlo) if tlo else 0, thi - tlo))
    lines.append("const uint32_t g_tls_vars = 0x%xu, g_tls_vars_size = 0x%xu;" % (
        rel(tvars.addr) if tvars else 0, tvars.size if tvars else 0))
    lines.append("const uint32_t g_entry = 0x%xu;" % rel(m.entry))
    mi = m.section("__DATA_CONST", "__mod_init_func")
    lines.append("const uint32_t g_mod_init = 0x%xu, g_mod_init_count = %d;" % (
        rel(mi.addr) if mi else 0, (mi.size // 8) if mi else 0))
    cl = m.section("__DATA_CONST", "__objc_classlist")
    mn = m.section("__TEXT", "__objc_methname")
    lines.append("const uint32_t g_objc_classlist = 0x%xu, g_objc_classlist_count = %d;" % (
        rel(cl.addr) if cl else 0, (cl.size // 8) if cl else 0))
    lines.append("const uint32_t g_objc_methname = 0x%xu, g_objc_methname_size = 0x%xu;" % (
        rel(mn.addr) if mn else 0, mn.size if mn else 0))
    with open(os.path.join(out, "tables.c"), "w") as f:
        f.write("\n".join(lines) + "\n")


SUPPORTED_TEXT_SHA256 = "aa22c7cda95826f0443d3487dfea7dae3ed96adaae2c381c0094856c7fc7de9b"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("exe")
    ap.add_argument("out")
    ap.add_argument("--only", help="comma-separated function addresses (debug)")
    ap.add_argument("--natives", action="append", default=[],
                    help="file listing guest functions replaced by natives (may be given more than once)")
    ap.add_argument("--timed", help="file listing guest functions timed on the device (MINA_FPS)")
    ap.add_argument("--profile", action="store_true", help="functions record their index for the sampling profiler")
    ap.add_argument("--jtab", action="store_true", help="jump tables switched on the target's index (a table, not compares)")
    ap.add_argument("--memtrace", help="file of 'kind substring' lines: calls traced as segments (runtime/src/memtrace.c)")
    ap.add_argument("--hooks", help="file of 'ADDR NAME TARGET [ARG...]' lines: natives called inside functions")
    ap.add_argument("--hot", help="file listing the functions that run (tools/vita/hot_list.py); the others are compiled for size")
    args = ap.parse_args()
    global JTAB_INDEX
    if args.jtab:
        JTAB_INDEX = True
    prog = Program(args.exe)
    # every address in gen.py's patches, runtime/natives.txt and runtime/src is this build's
    import hashlib
    have = hashlib.sha256(prog.m.read(prog.text.addr, prog.text.size)).hexdigest()
    if have != SUPPORTED_TEXT_SHA256:
        raise SystemExit(
            "this executable is not the game version mina-recomp supports (its arm64 code differs):\n"
            "  supported: the Steam macOS build of October 2026 (MinaTheHollower: universal, 37315696 bytes)\n"
            "  __text sha256: %s, expected %s\n"
            "The addresses the runtime patches and replaces are that build's; see README (Game version)."
            % (have, SUPPORTED_TEXT_SHA256))
    hot = None
    if args.hot and os.path.exists(args.hot):
        with open(args.hot) as f:
            hot = {w for line in f for w in line.split("#", 1)[0].split()}
    if args.memtrace:
        with open(args.memtrace) as f:
            for line in f:
                line = line.split("#")[0].split()
                if len(line) == 2:
                    MEMTRACE.append((line[1], int(line[0])))
    if args.hooks and os.path.exists(args.hooks):
        with open(args.hooks) as f:
            for line in f:
                line = line.split("#", 1)[0].split()
                if len(line) == 2 and line[0] == "storewatch":
                    STOREWATCH.add(int(line[1], 16))
                elif len(line) >= 3:
                    HOOKS[int(line[0], 16)] = (line[1], int(line[2], 16), line[3:])
    natives = set()
    for path in args.natives:
        with open(path) as f:
            for line in f:
                line = line.split("#", 1)[0].strip()
                if line:
                    natives.add(line)
    if args.natives:
        known = set(prog.names.values())
        for n in sorted(natives - known):
            print("warning: native %s matches no function" % n, file=sys.stderr)
    timed = []
    timed_calls = set()
    if args.timed and os.path.exists(args.timed):
        with open(args.timed) as f:
            for line in f:
                line = line.split("#", 1)[0].strip()
                if line.startswith("*"):
                    timed_calls.add(line[1:])
                elif line:
                    timed.append(line)
        for n in timed:
            if n not in set(prog.names.values()):
                print("warning: timed %s matches no function" % n, file=sys.stderr)
    os.makedirs(args.out, exist_ok=True)

    funcs = sorted(prog.funcs)
    profile_index = {a: k for k, (a, _) in enumerate(funcs)} if args.profile else None
    if args.only:
        want = {int(x, 16) for x in args.only.split(",")}
        funcs = [f for f in funcs if f[0] in want]

    import io
    with io.StringIO() as f:
        f.write("/* generated */\n#ifndef MINA_FUNCS_H\n#define MINA_FUNCS_H\n#include \"recomp.h\"\n")
        if args.profile:
            # the call profile (runtime/src/profile.c): the functions run on g_cp_ctx's thread
            f.write("extern Ctx *volatile g_cp_ctx;\nvoid cp_call(Ctx *c, uint32_t k, void (*fn)(Ctx *));\n")
        for a, _ in sorted(prog.funcs):
            f.write("void %s(Ctx *c)%s;\n" % (cname(a), temperature(prog, a, natives, hot)))
        f.write("#endif\n")
        header = f.getvalue()
    hp = os.path.join(args.out, "funcs.h")
    if not os.path.exists(hp) or open(hp).read() != header:
        with open(hp, "w") as f:
            f.write(header)

    errors = 0
    files = []
    texts = []
    for k in range(0, len(funcs), FUNCS_PER_FILE):
        chunk = funcs[k:k + FUNCS_PER_FILE]
        path = os.path.join(args.out, "funcs_%03d.c" % (k // FUNCS_PER_FILE))
        files.append(os.path.basename(path))
        parts = ['/* generated by tools/recomp/gen.py */\n#include "funcs.h"\n\n']
        for a, e in chunk:
            try:
                parts.append(gen_function(prog, a, e, natives, timed, timed_calls, profile_index, hot))
            except GenError as ex:
                errors += 1
                print("error in %s (%#x): %s" % (prog.names.get(a, "?"), a, ex), file=sys.stderr)
                parts.append("void %s(Ctx *c) { rt_unimpl(c, 0x%xu, \"generator error\"); }\n" % (cname(a), rel(a)))
            parts.append("\n")
        text = "".join(parts)
        texts.append((path, text))
    texts = filter_call_stores(prog, natives, texts)
    for path, text in texts:
        old = None
        if os.path.exists(path):
            with open(path) as f:
                old = f.read()
        if old != text:
            with open(path, "w") as f:
                f.write(text)
    write_tables(prog, args.out)
    tl = ['#include "recomp.h"', "const char *const g_timed_names[] = {"]
    tl += ['    "%s",' % n for n in timed] + ['    0', "};", "const int g_timed_count = %d;" % len(timed),
                                                 "uint64_t g_timed_ns[%d];" % max(1, len(timed)),
                                                 "uint32_t g_timed_calls[%d];" % max(1, len(timed))]
    tp = os.path.join(args.out, "timed.c")
    tt = "\n".join(tl) + "\n"
    if not os.path.exists(tp) or open(tp).read() != tt:
        with open(tp, "w") as f:
            f.write(tt)
    with open(os.path.join(args.out, "files.txt"), "w") as f:
        f.write("\n".join(files + ["timed.c"]) + "\n")
    print("%d functions, %d files, %d errors" % (len(funcs), len(files), errors))


if __name__ == "__main__":
    main()
