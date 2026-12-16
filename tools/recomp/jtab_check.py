#!/usr/bin/env python3
# Checks gen --jtab: tools/recomp/jtab_check.py GEN_OFF_DIR GEN_ON_DIR. Every jump-table site of the
# off build (switch on the address) has, in the on build, the same targets (index from the lowest
# target, x4) and the same rt_bad_jump pc and register, and the files are identical outside them.
import re, sys, glob, os
off_dir, on_dir = sys.argv[1], sys.argv[2]
re_sw = re.compile(r'^\s*switch \((x\d+)\) \{$')
re_case = re.compile(r'^\s*case 0x([0-9a-f]+)ull: goto (L_[0-9a-f]+);$')
re_def = re.compile(r'^\s*default: rt_bad_jump\(c, 0x([0-9a-f]+)u, (x\d+)\);$')
re_on0 = re.compile(r'^\s*\{ const uint64_t d_ = (x\d+) - 0x([0-9a-f]+)ull;$')
re_on1 = re.compile(r'^\s*if \(d_ <= 0x([0-9a-f]+)ull && !\(d_ & 3\)\) switch \(\(uint32_t\)\(d_ >> 2\)\) \{$')
re_oncase = re.compile(r'^\s*case (\d+)u: goto (L_[0-9a-f]+);$')
re_onend = re.compile(r'^\s*rt_bad_jump\(c, 0x([0-9a-f]+)u, (x\d+)\); \}$')
def sites_off(lines):
    out = []; i = 0
    while i < len(lines):
        m = re_sw.match(lines[i])
        if m:
            reg = m.group(1); cases = {}; i += 1
            while re_case.match(lines[i]):
                c = re_case.match(lines[i]); cases[int(c.group(1), 16)] = c.group(2); i += 1
            d = re_def.match(lines[i]); assert d and d.group(2) == reg, lines[i]
            assert lines[i + 1].strip() == '}'
            out.append((reg, int(d.group(1), 16), cases)); i += 2; continue
        i += 1
    return out
def sites_on(lines):
    out = []; i = 0
    while i < len(lines):
        m = re_on0.match(lines[i])
        if m:
            reg, base = m.group(1), int(m.group(2), 16)
            s1 = re_on1.match(lines[i + 1]); assert s1, lines[i + 1]
            span = int(s1.group(1), 16); i += 2; cases = {}
            while re_oncase.match(lines[i]):
                c = re_oncase.match(lines[i]); k = int(c.group(1))
                assert 4 * k <= span
                cases[base + 4 * k] = c.group(2); i += 1
            assert lines[i].strip() == '}', lines[i]
            e = re_onend.match(lines[i + 1]); assert e and e.group(2) == reg, lines[i + 1]
            # every value in range not a case falls through to rt_bad_jump; values outside too
            assert min(cases) == base and max(cases) == base + span
            out.append((reg, int(e.group(1), 16), cases)); i += 2; continue
        i += 1
    return out
n = 0; rest_same = 0
for f in sorted(glob.glob(os.path.join(off_dir, 'funcs_*.c'))):
    a = open(f).read().split('\n'); b = open(os.path.join(on_dir, os.path.basename(f))).read().split('\n')
    so, sn = sites_off(a), sites_on(b)
    assert len(so) == len(sn), (f, len(so), len(sn))
    for x, y in zip(so, sn):
        assert x == y, (f, x[1], y[1])
        n += 1
    # everything outside the sites identical: strip both forms and compare
    def strip(lines, on):
        out = []; i = 0
        while i < len(lines):
            if (not on and re_sw.match(lines[i])) or (on and re_on0.match(lines[i])):
                out.append('<SITE>'); i += 1
                while not (re_def.match(lines[i]) if not on else re_onend.match(lines[i])):
                    i += 1
                i += 1 if on else 2
                continue
            out.append(lines[i]); i += 1
        return out
    assert strip(a, False) == strip(b, True), f
    rest_same += 1
print("sites checked: %d, same targets and same bad-jump pc/register in each; %d files identical outside them" % (n, rest_same))
