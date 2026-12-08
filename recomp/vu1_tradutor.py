#!/usr/bin/env python3
# vu1_tradutor.py — traduz os microprogramas do VU1 (coletados com RDA_VU1_COLETA) para C nativo.
# Cada instrução vira C já decodificado, com o mesmo comportamento do interpretador (vu_core.inc):
# mesmos atrasos de flags, Q/P e paradas. Instruções raras chamam o interpretador para aquela instrução.
# Port nativo do Dead Aim por haaisexyz.   Uso: vu1_tradutor.py pasta_coleta saida.c
import sys, os, struct, glob
VU0 = '--vu0' in sys.argv
MASK = 511 if VU0 else 2047          # memória de programa: 4 KB no VU0, 16 KB no VU1
CODE = 4096 if VU0 else 16384
PFX = 'vu0' if VU0 else 'vu1'

def reach(code, entry):
    s = _reach(code, [entry])
    # desvios calculados: "IADDIU viX, vi0, endereço" + "JR viX" (o jogo chama sub-rotinas assim).
    # Os endereços carregados em registradores usados por JR/JALR também viram pontos de entrada.
    while True:
        jr = set(); roots = set()
        for a in s:
            lo, hi = struct.unpack_from('<II', code, a * 8)
            if hi >> 31 & 1: continue
            if (lo >> 25) in (0x24, 0x25): jr.add((lo >> 11) & 15)
        for a in s:
            lo, hi = struct.unpack_from('<II', code, a * 8)
            if hi >> 31 & 1: continue
            if (lo >> 25) == 0x08 and ((lo >> 11) & 15) == 0 and ((lo >> 16) & 15) in jr:
                imm = ((lo >> 10) & 0x7800) | (lo & 0x7FF)
                if imm <= MASK and imm not in s: roots.add(imm)
        if not roots: return s
        s = sorted(set(s) | set(_reach(code, list(roots))))

def _reach(code, entries):
    seen = set(); todo = list(entries)
    while todo:
        pc = todo.pop() & MASK
        while pc not in seen:
            seen.add(pc)
            lo, hi = struct.unpack_from('<II', code, pc * 8)
            ib, eb = hi >> 31 & 1, hi >> 30 & 1
            if eb:
                seen.add((pc + 1) & MASK); break
            if not ib:
                op = lo >> 25
                imm = (lo & 0x7FF) - (0x800 if lo & 0x400 else 0)
                if op in (0x20, 0x21) or 0x28 <= op <= 0x2F:
                    todo += [pc + 1 + imm, pc + 1]
                    if op == 0x20: seen.add((pc + 1) & MASK); break
                    todo.append(pc + 2); break
                if op in (0x24, 0x25):
                    seen.add((pc + 1) & MASK)
                    if op == 0x25: todo.append(pc + 2)
                    break
            pc = (pc + 1) & MASK
    return sorted(seen)

C = 'xyzw'
# Flag elision: the flag queue (flag_push: every FMAC result's MAC/status, every VCLIP's clip, each visible 4 cycles
# later) was a third of the VU1 thread's time, and almost every push is overwritten before anyone looks. A reader
# (FMAND, FCAND...) sees the newest push at least 4 cycles old; a push 4+ instructions before it is surely visible
# (each instruction takes at least one cycle) and hides every older one. So a push is kept only when, on some path
# from it, a reader or the end of the program comes before such a hiding push (flag_vivos below, a backward pass
# over the program's branches; an unknown jump target counts as a reader right there). The end of a program
# applies every pending push, so only the last one before it matters. A fallback to the interpreter (an unknown
# jump target) first pushes the current values, the latest ones the left-out pushes would have carried.
ELIDE = {'mac': False, 'clip': False}
FLAG_MS = (0x14, 0x15, 0x16, 0x17, 0x18, 0x1A, 0x1B)   # FSEQ FSSET FSAND FSOR FMEQ FMAND FMOR
FLAG_CLIP = (0x10, 0x11, 0x12, 0x13, 0x1C)              # FCEQ FCSET FCAND FCOR FCGET
def mac_push(): return '' if ELIDE['mac'] else ' flag_push(1);'
def clip_push(): return '' if ELIDE['clip'] else ' flag_push(2);'
def paradas_sup(w):
    dest = (w >> 21) & 15; ft = (w >> 16) & 31; fs = (w >> 11) & 31; bc = w & 3; op = w & 0x3F; bcm = 8 >> bc
    if op < 0x3C:
        if op < 0x1C: return [(fs, dest), (ft, bcm)]
        if op < 0x28: return [(fs, dest)]
        if op == 0x2E: return [(fs, 0xE), (ft, 0xE)]
        return [(fs, dest), (ft, dest)]
    op2 = ((w >> 4) & 0x7C) | bc
    if op2 < 0x10: return [(fs, dest), (ft, bcm)]
    if op2 < 0x18 or op2 == 0x1D: return [(fs, dest)]
    if op2 < 0x1C: return [(fs, dest), (ft, bcm)]
    if op2 == 0x1F: return [(fs, 0xE), (ft, 1)]
    if op2 < 0x28: return [(fs, dest)]
    if op2 == 0x2E: return [(fs, 0xE), (ft, 0xE)]
    if op2 < 0x2E: return [(fs, dest), (ft, dest)]
    return []
def paradas_inf(w):
    op = w >> 25; dest = (w >> 21) & 15; ft = (w >> 16) & 31; fs = (w >> 11) & 31
    if op == 0x01: return [(fs, dest)]
    if op != 0x40 or (w & 0x3F) < 0x3C: return []
    op2 = ((w >> 4) & 0x7C) | (w & 3); fsm = 8 >> ((w >> 21) & 3); ftm = 8 >> ((w >> 23) & 3)
    if op2 in (0x30, 0x35, 0x37): return [(fs, dest)]
    if op2 == 0x31: return [(fs, 0xF)]
    if op2 in (0x38, 0x3A): return [(fs, fsm), (ft, ftm)]
    if op2 == 0x39: return [(ft, ftm)]
    if op2 in (0x3C, 0x42, 0x43): return [(fs, fsm)]
    if op2 in (0x70, 0x71, 0x72, 0x73): return [(fs, 0xE)]
    if op2 == 0x74: return [(fs, 0xC)]
    if op2 == 0x75: return [(fs, 0xA)]
    if op2 == 0x76: return [(fs, 0xF)]
    if op2 in (0x78, 0x79, 0x7A, 0x7C, 0x7D, 0x7E): return [(fs, fsm)]
    return []
def esperas(lst):
    s = []
    for r, m in lst:
        if not r or not m: continue
        for k in range(4):
            if m & (8 >> k): s.append('if (u->rdy[%d][%d] > u->cyc) u->cyc = u->rdy[%d][%d];' % (r, k, r, k))
    return ' '.join(s)

def flag_vivos(code, r):
    """{address: (MAC/status push needed, clip push needed)} for the program's instructions."""
    rs = set(r); FULL = 0x1F; END = 1 << 4
    succ = {a: set() for a in r}   # successors; 'U' unknown (a reader), 'E' end of the program
    for a in r:
        lo, hi = struct.unpack_from('<II', code, a * 8)
        ib, eb = hi >> 31 & 1, hi >> 30 & 1
        n1 = (a + 1) & MASK
        succ[a].add(n1 if n1 in rs else 'U')
        if eb:
            if n1 in succ: succ[n1].add('E')
            continue
        if ib: continue
        op = lo >> 25
        imm = (lo & 0x7FF) - (0x800 if lo & 0x400 else 0)
        tgt = (a + 1 + imm) & MASK
        n2 = (a + 2) & MASK
        if n1 not in succ: continue
        if op in (0x20, 0x21) or 0x28 <= op <= 0x2F:   # the delay slot goes on to the target (or past it)
            succ[n1].add(tgt if tgt in rs else 'U')
            succ[n1].add(n2 if n2 in rs else 'U')
        elif op in (0x24, 0x25):
            succ[n1].add('U')
    info = {}
    for a in r:
        lo, hi = struct.unpack_from('<II', code, a * 8)
        ELIDE['mac'] = ELIDE['clip'] = False
        uc = upper(hi & 0x07FFFFFF)
        push1 = uc is None or 'flag_push(1)' in uc[1]
        push2 = uc is None or 'flag_push(2)' in uc[0]
        rd1 = rd2 = False
        if not (hi >> 31 & 1):
            op = lo >> 25
            if lower(lo, a) is None: rd1 = rd2 = True
            if op in FLAG_MS: rd1 = True
            if op in FLAG_CLIP: rd2 = True
        info[a] = (push1, push2, rd1, rd2)
    def shift(R, push):
        out = 0
        for t in range(5):
            if R >> t & 1:
                t2 = t + 1
                if push:
                    if t2 < 4: out |= 1 << t2
                else: out |= 1 << min(t2, 4)
        return out
    vivos = {a: [False, False] for a in r}
    for kind in (0, 1):
        before = {a: 0 for a in r}
        changed = True
        while changed:
            changed = False
            for a in reversed(r):
                R = 0
                for sx in succ[a]:
                    R |= FULL if sx == 'U' else END if sx == 'E' else before[sx]
                push, rd = info[a][kind], info[a][2 + kind]
                if push and R: vivos[a][kind] = True
                nb = shift(R, push) | (1 if rd else 0)
                if nb | before[a] != before[a]:
                    before[a] |= nb; changed = True
    return vivos

def upper(w):
    """C para a instrução superior (calcula e guarda em P, como upper())."""
    dest = (w >> 21) & 15; ft = (w >> 16) & 31; fs = (w >> 11) & 31; fd = (w >> 6) & 31; bc = w & 3; op = w & 0x3F
    S = lambda k: 'u->vf[%d][%d]' % (fs, k); T = lambda k: 'u->vf[%d][%d]' % (ft, k); A = lambda k: 'u->acc[%d]' % k
    def store(expr, flags=1, acc=False, d=dest, target=None):
        ks = [k for k in range(4) if d & (8 >> k)]
        pre = ' '.join('r[%d] = %s;' % (k, expr(k)) for k in ks)
        tgt = fd if target is None else target
        com = []
        if acc or flags:
            mac = ' | '.join('(r[%d] == 0.0f ? %du : 0u) | (signbit(r[%d]) ? %du : 0u)' % (k, 1 << (3 - k), k, 1 << (7 - k)) for k in ks) or '0u'
            com.append('{ uint32_t mac = %s;' % mac)
        for k in ks:
            v = 'clampf(r[%d])' % k if (acc or flags) else 'r[%d]' % k
            if acc: com.append('u->acc[%d] = %s; u->acc_rdy[%d] = u->cyc + 4;' % (k, v, k))
            elif tgt: com.append('u->vf[%d][%d] = %s; u->rdy[%d][%d] = u->cyc + 4;' % (tgt, k, v, tgt, k))
        if acc or flags:
            com.append('u->mac_i = mac; { uint32_t st = ((mac & 0xF) ? 1u : 0u) | ((mac & 0xF0) ? 2u : 0u); u->status_i = (u->status_i & 0xFF0) | st | (st << 6); }' + mac_push() + ' }')
        return (pre, ' '.join(com))
    if op < 0x3C:
        b = T(bc)
        tb = {0x00: lambda k: '%s + %s' % (S(k), b), 0x04: lambda k: '%s - %s' % (S(k), b), 0x08: lambda k: '%s + %s * %s' % (A(k), S(k), b),
              0x0C: lambda k: '%s - %s * %s' % (A(k), S(k), b), 0x18: lambda k: '%s * %s' % (S(k), b)}
        if (op & 0x3C) in tb and op < 0x1C: return store(tb[op & 0x3C])
        if (op & 0x3C) == 0x10: return store(lambda k: 'vu_maxf(%s, %s)' % (S(k), b), 0)
        if (op & 0x3C) == 0x14: return store(lambda k: 'vu_minf(%s, %s)' % (S(k), b), 0)
        q = {0x1C: ('%s * u->q', 1), 0x1E: ('%s * u->i', 1), 0x20: ('%s + u->q', 1), 0x22: ('%s + u->i', 1), 0x24: ('%s - u->q', 1), 0x26: ('%s - u->i', 1)}
        if op in q: return store(lambda k: q[op][0] % S(k))
        if op == 0x1D: return store(lambda k: 'vu_maxf(%s, u->i)' % S(k), 0)
        if op == 0x1F: return store(lambda k: 'vu_minf(%s, u->i)' % S(k), 0)
        m = {0x21: '+', 0x23: '+', 0x25: '-', 0x27: '-'}
        if op in m: return store(lambda k: '%s %s %s * %s' % (A(k), m[op], S(k), 'u->q' if op in (0x21, 0x25) else 'u->i'))
        v = {0x28: lambda k: '%s + %s' % (S(k), T(k)), 0x29: lambda k: '%s + %s * %s' % (A(k), S(k), T(k)), 0x2A: lambda k: '%s * %s' % (S(k), T(k)),
             0x2C: lambda k: '%s - %s' % (S(k), T(k)), 0x2D: lambda k: '%s - %s * %s' % (A(k), S(k), T(k))}
        if op in v: return store(v[op])
        if op == 0x2B: return store(lambda k: 'vu_maxf(%s, %s)' % (S(k), T(k)), 0)
        if op == 0x2F: return store(lambda k: 'vu_minf(%s, %s)' % (S(k), T(k)), 0)
        if op == 0x2E: return store(lambda k: ['%s - %s * %s' % (A(0), S(1), T(2)), '%s - %s * %s' % (A(1), S(2), T(0)), '%s - %s * %s' % (A(2), S(0), T(1))][k], 1, d=0xE)
        return None
    op2 = ((w >> 4) & 0x7C) | bc
    b = T(bc)
    ta = {0x00: lambda k: '%s + %s' % (S(k), b), 0x04: lambda k: '%s - %s' % (S(k), b), 0x08: lambda k: '%s + %s * %s' % (A(k), S(k), b),
          0x0C: lambda k: '%s - %s * %s' % (A(k), S(k), b), 0x18: lambda k: '%s * %s' % (S(k), b)}
    if op2 < 0x10 or 0x18 <= op2 < 0x1C: return store(ta[op2 & 0x3C], acc=True)
    if 0x10 <= op2 < 0x14:
        sc = ['1.f', '1.f / 16', '1.f / 4096', '1.f / 32768'][op2 & 3]
        ks = [k for k in range(4) if dest & (8 >> k)]
        return ('{ int32_t iv[4]; memcpy(iv, u->vf[%d], 16); %s }' % (fs, ' '.join('r[%d] = iv[%d] * (%s);' % (k, k, sc) for k in ks)), ' '.join('u->vf[%d][%d] = r[%d]; u->rdy[%d][%d] = u->cyc + 4;' % (ft, k, k, ft, k) for k in ks) if ft else '')
    if 0x14 <= op2 < 0x18:
        sc = ['1.f', '16.f', '4096.f', '32768.f'][op2 & 3]
        ks = [k for k in range(4) if dest & (8 >> k)]
        return (' '.join('{ int32_t iv = f2i(%s * %s); memcpy(&r[%d], &iv, 4); }' % (S(k), sc, k) for k in ks), ' '.join('u->vf[%d][%d] = r[%d]; u->rdy[%d][%d] = u->cyc + 4;' % (ft, k, k, ft, k) for k in ks) if ft else '')
    qa = {0x1C: ('%s * u->q', ''), 0x1E: ('%s * u->i', ''), 0x20: ('%s + u->q', ''), 0x22: ('%s + u->i', ''), 0x24: ('%s - u->q', ''), 0x26: ('%s - u->i', '')}
    if op2 in qa: return store(lambda k: qa[op2][0] % S(k), acc=True)
    if op2 == 0x1D: return store(lambda k: 'fabsf(%s)' % S(k), 0, target=ft)
    if op2 == 0x1F:
        return (('{ float wv = fabsf(%s); uint32_t f = 0; if (%s > wv) f |= 1; if (%s < -wv) f |= 2; if (%s > wv) f |= 4; if (%s < -wv) f |= 8; '
                'if (%s > wv) f |= 16; if (%s < -wv) f |= 32; u->clip_i = ((u->clip_i << 6) | f) & 0xFFFFFF;' + clip_push() + ' }') % (T(3), S(0), S(0), S(1), S(1), S(2), S(2)), '')
    ma = {0x21: '+', 0x23: '+', 0x25: '-', 0x27: '-'}
    if op2 in ma: return store(lambda k: '%s %s %s * %s' % (A(k), ma[op2], S(k), 'u->q' if op2 in (0x21, 0x25) else 'u->i'), acc=True)
    va = {0x28: lambda k: '%s + %s' % (S(k), T(k)), 0x29: lambda k: '%s + %s * %s' % (A(k), S(k), T(k)), 0x2A: lambda k: '%s * %s' % (S(k), T(k)),
          0x2C: lambda k: '%s - %s' % (S(k), T(k)), 0x2D: lambda k: '%s - %s * %s' % (A(k), S(k), T(k))}
    if op2 in va: return store(va[op2], acc=True)
    if op2 == 0x2E: return store(lambda k: ['%s * %s' % (S(1), T(2)), '%s * %s' % (S(2), T(0)), '%s * %s' % (S(0), T(1))][k], acc=True, d=0xE)
    if op2 in (0x2F, 0x30): return ('', '')
    return None

def lq(ft, dest, qw):
    """vf_load written out: the chosen lanes from VU memory, ready 4 cycles later (nothing for vf0)."""
    ks = [k for k in range(4) if dest & (8 >> k)]
    if not ft or not ks: return ''
    return '{ const uint8_t* p_ = u->mem + memaddr(%s); %s }' % (qw, ' '.join(
        'memcpy(&u->vf[%d][%d], p_ + %d, 4); u->rdy[%d][%d] = u->cyc + 4;' % (ft, k, 4 * k, ft, k) for k in ks))
def sq(fs, dest, qw):
    """vf_store written out: the chosen lanes of vf[fs] into VU memory."""
    ks = [k for k in range(4) if dest & (8 >> k)]
    if not ks: return ''
    return '{ uint8_t* p_ = u->mem + memaddr(%s); %s }' % (qw, ' '.join('memcpy(p_ + %d, &u->vf[%d][%d], 4);' % (4 * k, fs, k) for k in ks))

def lower(w, pc):
    """(C, é_desvio) para a instrução inferior; None = usa o interpretador."""
    op = w >> 25; dest = (w >> 21) & 15; ft = (w >> 16) & 31; fs = (w >> 11) & 31; fd = (w >> 6) & 31
    it, is_, id_ = ft & 15, fs & 15, fd & 15
    imm11 = (w & 0x7FF) - (0x800 if w & 0x400 else 0)
    imm15 = ((w >> 10) & 0x7800) | (w & 0x7FF)
    tgt = (pc + 1 + imm11) & MASK
    vi = lambda r: 'u->vi[%d]' % r
    def vset(r, e): return '' if not r else 'u->vi[%d] = (int16_t)(%s);' % (r, e)
    def vbk(r, e): return '' if not r else 'vi_set_bk(%d, %s);' % (r, e)
    if op == 0x00: return (lq(ft, dest, '%s + %d' % (vi(is_), imm11)), 0)
    if op == 0x01: return (sq(fs, dest, '%s + %d' % (vi(it), imm11)), 0)
    if op == 0x04:
        k = 0 if dest & 8 else 1 if dest & 4 else 2 if dest & 2 else 3
        return ('{ int32_t v; memcpy(&v, u->mem + memaddr(%s + %d) + %d, 4); %s }' % (vi(is_), imm11, k * 4, vset(it, 'v & 0xFFFF')), 0)
    if op == 0x05:
        ks = [k for k in range(4) if dest & (8 >> k)]
        return ('{ uint32_t a = memaddr(%s + %d), v = (uint16_t)%s; %s }' % (vi(is_), imm11, vi(it), ' '.join('memcpy(u->mem + a + %d, &v, 4);' % (k * 4) for k in ks)), 0)
    if op == 0x08: return (vbk(it, '%s + %d' % (vi(is_), imm15)), 0)
    if op == 0x09: return (vbk(it, '%s - %d' % (vi(is_), imm15)), 0)
    if op == 0x12: return ('flags_sync(); u->vi[1] = (u->clip & 0x%06X) != 0;' % (w & 0xFFFFFF), 0)
    if op == 0x13: return ('flags_sync(); u->vi[1] = ((u->clip | 0x%06X) & 0xFFFFFF) == 0xFFFFFF;' % (w & 0xFFFFFF), 0)
    if op == 0x10: return ('flags_sync(); u->vi[1] = (u->clip & 0xFFFFFF) == 0x%06X;' % (w & 0xFFFFFF), 0)
    if op == 0x1A: return ('flags_sync(); ' + vset(it, 'u->mac & %s' % vi(is_)), 0)
    if op == 0x1B: return ('flags_sync(); ' + vset(it, 'u->mac | %s' % vi(is_)), 0)
    if op == 0x1C: return ('flags_sync(); ' + vset(it, 'u->clip & 0xFFF'), 0)
    if op == 0x20: return ('nx = %d;' % tgt, 1)
    if op == 0x21: return ('%s nx = %d;' % (vset(it, str((pc + 2) & MASK)), tgt), 1)
    if op == 0x24: return ('nx = u->vi[%d] & u->codemask;' % is_, 1)
    if op == 0x25: return ('{ int t = u->vi[%d] & u->codemask; %s nx = t; }' % (is_, vset(it, str((pc + 2) & MASK))), 1)
    cond = {0x28: 'vi_br(%d) == vi_br(%d)' % (is_, it), 0x29: 'vi_br(%d) != vi_br(%d)' % (is_, it), 0x2C: '(int16_t)vi_br(%d) < 0' % is_,
            0x2D: '(int16_t)vi_br(%d) > 0' % is_, 0x2E: '(int16_t)vi_br(%d) <= 0' % is_, 0x2F: '(int16_t)vi_br(%d) >= 0' % is_}
    if op in cond: return ('nx = (%s) ? %d : -1;' % (cond[op], tgt), 1)
    if op != 0x40: return None
    f = w & 0x3F
    if f == 0x30: return (vbk(id_, '%s + %s' % (vi(is_), vi(it))), 0)
    if f == 0x31: return (vbk(id_, '%s - %s' % (vi(is_), vi(it))), 0)
    if f == 0x32: return (vbk(it, '%s + %d' % (vi(is_), fd - 32 if fd & 16 else fd)), 0)
    if f == 0x34: return (vbk(id_, '%s & %s' % (vi(is_), vi(it))), 0)
    if f == 0x35: return (vbk(id_, '%s | %s' % (vi(is_), vi(it))), 0)
    if f < 0x3C: return None
    op2 = ((w >> 4) & 0x7C) | (w & 3); fsf = (w >> 21) & 3; ftf = (w >> 23) & 3
    ks = [k for k in range(4) if dest & (8 >> k)]
    if op2 == 0x30:
        if not ft: return ('', 0)
        return ('%s pronto_vf(%d, %d, 4);' % (' '.join('u->vf[%d][%d] = u->vf[%d][%d];' % (ft, k, fs, k) for k in ks), ft, dest), 0)
    if op2 == 0x34: return ('%s %s' % (lq(ft, dest, vi(is_)), vbk(is_, '%s + 1' % vi(is_))), 0)
    if op2 == 0x35: return ('%s %s' % (sq(fs, dest, vi(it)), vbk(it, '%s + 1' % vi(it))), 0)
    if op2 == 0x38: return ('{ float a = u->vf[%d][%d], b = u->vf[%d][%d]; fdiv_inicia(b == 0 ? ((signbit(a) ^ signbit(b)) ? -3.4028235e38f : 3.4028235e38f) : clampf(a / b), 7); }' % (fs, fsf, ft, ftf), 0)
    if op2 == 0x39: return ('fdiv_inicia(sqrtf(fabsf(u->vf[%d][%d])), 7);' % (ft, ftf), 0)
    if op2 == 0x3A: return ('{ float b = sqrtf(fabsf(u->vf[%d][%d])); fdiv_inicia(b == 0 ? 3.4028235e38f : clampf(u->vf[%d][%d] / b), 13); }' % (ft, ftf, fs, fsf), 0)
    if op2 == 0x3C: return ('{ int32_t v; memcpy(&v, &u->vf[%d][%d], 4); %s }' % (fs, fsf, vbk(it, 'v & 0xFFFF')), 0)
    if op2 == 0x3D:
        if not ft: return ('', 0)
        return ('{ int32_t v = (int16_t)u->vi[%d]; %s pronto_vf(%d, %d, 4); }' % (is_, ' '.join('memcpy(&u->vf[%d][%d], &v, 4);' % (ft, k) for k in ks), ft, dest), 0)
    return None

def main():
    progs = {}
    dirs = [sys.argv[1]]
    # extra folders (--seed-dir, repeatable): earlier collections and the programs taken from the executable
    # (vu_extrai.py); identical reachable ranges are translated once
    for i, a in enumerate(sys.argv):
        if a == '--seed-dir' and i + 1 < len(sys.argv): dirs.insert(0, sys.argv[i + 1])
    files = [path for directory in dirs
             for path in sorted(glob.glob(os.path.join(directory, PFX + '_*.bin')))]
    for f in files:
        d = open(f, 'rb').read()
        if len(d) != CODE + 4:
            continue
        entry = struct.unpack_from('<I', d, 0)[0]
        if entry > MASK:
            continue
        code = d[4:]
        r = reach(code, entry)
        key = (entry, tuple((a, code[a * 8:a * 8 + 8]) for a in r))
        progs.setdefault(key, (entry, code, r))
    # --partes N: the translated programs are spread over N files (<saída sem .c>_00.c ...) next to a small
    # main file with the table, so they compile in parallel; one 14 MB file kept GCC busy for minutes with
    # 2+ GB of memory at the end of the player's build. Every state vu_core.inc keeps is set up per run, so
    # each file having its own copy changes nothing. Without it: a single file, as before.
    partes = 1
    for i, a in enumerate(sys.argv):
        if a == '--partes' and i + 1 < len(sys.argv): partes = max(1, int(sys.argv[i + 1]))
    cab = '// GERADO por vu1_tradutor.py — microprogramas do %s traduzidos para C. Não editar.' % PFX.upper()
    natprog = 'typedef struct { uint16_t pc, nr; const uint16_t* r; const uint64_t* w; void (*fn)(VU*, int); } NatProg;'
    out = [cab, '#define VU_RUN_NAME %sn_interp' % PFX, '#include "vu_core.inc"', natprog, '']
    dados = []; funcs = []   # per program: its r/w arrays and its function
    tab = []; ninterp = 0; ntot = 0; nelide = [0, 0]; npush = [0, 0]
    for n, (entry, code, r) in enumerate(progs.values()):
        out = []
        rs = set(r); ranges = []; words = []
        for a in r:
            if ranges and ranges[-1][0] + ranges[-1][1] == a: ranges[-1][1] += 1
            else: ranges.append([a, 1])
            words.append(struct.unpack_from('<Q', code, a * 8)[0])
        out.append('static const uint16_t r%d[] = { %s };' % (n, ', '.join('%d, %d' % (a, l) for a, l in ranges)))
        out.append('static const uint64_t w%d[] = { %s };' % (n, ', '.join('0x%016XULL' % x for x in words)))
        # which flag pushes a reader can see (flag_vivos); RDA_VU_FLAGS_FULL=1 at translation keeps them all
        full = bool(os.environ.get('RDA_VU_FLAGS_FULL'))
        vivos = flag_vivos(code, r)
        cut = [False, False]
        for a in r:
            lo, hi = struct.unpack_from('<II', code, a * 8)
            ELIDE['mac'] = ELIDE['clip'] = False
            uc = upper(hi & 0x07FFFFFF)
            if uc is None: continue
            for kind, has in ((0, 'flag_push(1)' in uc[1]), (1, 'flag_push(2)' in uc[0])):
                if has:
                    npush[kind] += 1
                    if not vivos[a][kind] and not full: nelide[kind] += 1; cut[kind] = True
        fin = ('flag_push(1); ' if cut[0] else '') + ('flag_push(2); ' if cut[1] else '')
        # Per-instruction bookkeeping only where it can matter (it was most of the VU1 thread's time in the big
        # programs): the delayed-branch hand-over (cur/bt) only on a branch and on the instruction after one (its
        # delay slot; bt is -1 everywhere else), the reset of vf0/vi0 only after an instruction that can write them
        # (a load into vf0 or one left to the interpreter), and the instruction count once per run (from remaining).
        def branch_at(x):
            lo_, hi_ = struct.unpack_from('<II', code, x * 8)
            if hi_ >> 31 & 1: return False
            op_ = lo_ >> 25
            return op_ in (0x20, 0x21, 0x24, 0x25) or 0x28 <= op_ <= 0x2F or lower(lo_, x) is None
        isbr = {a: branch_at(a) for a in r}
        prevbr = {a: ((a - 1) & MASK) in rs and isbr[(a - 1) & MASK] for a in r}
        simple = not any(isbr[a] and prevbr[a] for a in r) and not os.environ.get('RDA_VU_LEAN_OFF')
        conta = '' if VU0 else 'g_vu1_instr += VU_MICRO_STEPS - remaining; '
        dados.append(out[:]); out = []
        fname = ('void %sn_p%d' % (PFX, n)) if partes > 1 else ('static void p%d' % n)
        out.append('%s(VU* u, int pc)\n{\n    VU* prevV = V; V = u; bk_reg = 0; bk_ate = 0;\n    int endf = 0, bt = -1, cur, nx = -1, remaining = VU_MICRO_STEPS; (void)nx;\n    goto despacho;' % fname)
        for i, a in enumerate(r):
            lo, hi = struct.unpack_from('<II', code, a * 8)
            ib, eb = hi >> 31 & 1, hi >> 30 & 1
            up = hi & 0x07FFFFFF
            ntot += 1
            s = ['L%d: {' % a,
                 '    if (!remaining) { pc = %d; goto fallback; }' % a,
                 '    remaining--;']
            st = esperas(paradas_sup(up) + ([] if ib else paradas_inf(lo)))
            if st: s.append('    ' + st)
            s.append('    amadurece();')
            ELIDE['mac'] = not full and not vivos[a][0]
            ELIDE['clip'] = not full and not vivos[a][1]
            uc = upper(up)
            ELIDE['mac'] = ELIDE['clip'] = False
            s.append('    float r[4];')
            if uc is None: s.append('    upper(0x%08Xu);' % up); ninterp += 1; commit = 'up_commit();'
            else:
                if uc[0]: s.append('    ' + uc[0])
                commit = uc[1]
            if ib: s.append('    { uint32_t iv = 0x%08Xu; memcpy(&u->i, &iv, 4); } nx = -1;' % lo)
            else:
                lc = lower(lo, a)
                if lc is None: s.append('    nx = lower(0x%08Xu, %d);' % (lo, a)); ninterp += 1
                elif lc[1]: s.append('    ' + lc[0])
                else: s.append('    %s nx = -1;' % lc[0])
            body = '\n'.join(s)
            if not simple or uc is None or 'lower(0x' in body or 'vf_load(0,' in body:
                commit += ' u->vf[0][0] = u->vf[0][1] = u->vf[0][2] = 0; u->vf[0][3] = 1; u->vi[0] = 0;'
            s.append('    %s u->cyc++;' % commit)
            hand = not simple or prevbr[a]
            if hand: s.append('    cur = bt; bt = nx;')
            elif isbr[a]: s.append('    bt = nx;')
            s.append('    if (endf) { %sesvazia(); V = prevV; return; }' % conta)
            if eb: s.append('    endf = 1;')
            if hand: s.append('    if (cur >= 0) { pc = cur; goto despacho; }')
            nxt = (a + 1) & MASK
            if not (i + 1 < len(r) and r[i + 1] == nxt): s.append('    pc = %d; goto despacho;' % nxt)
            s.append('}')
            out.append('\n'.join(s))
        out.append('despacho:\n    switch (pc) {\n    ' + ' '.join('case %d: goto L%d;' % (a, a) for a in r) + '\n    }')
        out.append('fallback:\n    %s%svu_interpret_loop(u, pc, endf, bt, remaining); V = prevV;\n}' % (fin, conta))
        funcs.append(out)
        tab.append(('{ %d, %d, r%d, w%d, ' % (entry, len(ranges), n, n)) + ('%sn_p%d }' % (PFX, n) if partes > 1 else 'p%d }' % n))
    fim = ['const NatProg g_%s_nat[] = { %s };' % (PFX, ', '.join(tab) if tab else '{ 0 }'),
           'const int g_%s_nat_n = %d;' % (PFX, len(tab))]
    if partes == 1:
        corpo = [cab, '#define VU_RUN_NAME %sn_interp' % PFX, '#include "vu_core.inc"', natprog, '']
        for d, f in zip(dados, funcs): corpo += d + f
        open(sys.argv[2], 'w').write('\n'.join(corpo + fim) + '\n')
    else:
        # biggest first into the lightest file: every file about the same size
        peso = [0] * partes; grupos = [[] for _ in range(partes)]
        for n in sorted(range(len(funcs)), key=lambda n: -sum(len(x) for x in funcs[n])):
            k = peso.index(min(peso)); grupos[k].append(n); peso[k] += sum(len(x) for x in funcs[n])
        base = sys.argv[2][:-2] if sys.argv[2].endswith('.c') else sys.argv[2]
        for k, g in enumerate(grupos):
            corpo = [cab, '#define VU_RUN_NAME %sn_interp_%02d' % (PFX, k), '#include "vu_core.inc"', '']
            for n in sorted(g): corpo += funcs[n]
            open('%s_%02d.c' % (base, k), 'w').write('\n'.join(corpo) + '\n')
        corpo = [cab, '#include "vu.h"', natprog]
        corpo += ['void %sn_p%d(VU*, int);' % (PFX, n) for n in range(len(funcs))]
        for d in dados: corpo += d
        open(sys.argv[2], 'w').write('\n'.join(corpo + fim) + '\n')
    print('%d native variants (%d instruction pairs, %d interpreted instruction halves; flag pushes left out: MAC/status %d of %d, clip %d of %d)' % (len(tab), ntot, ninterp, nelide[0], npush[0], nelide[1], npush[1]), file=sys.stderr)

main()
