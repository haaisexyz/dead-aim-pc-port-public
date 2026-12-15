#!/usr/bin/env python3
"""Recompilador estático do Dead Aim: traduz cada função MIPS R5900 do SLUS_206.69 para C.
Port nativo por haaisexyz. Cada função vira `void f_XXXXXXXX(Ctx* c)`; os registradores ficam
no contexto `c`, a memória do PS2 em `ram` (veja runtime/recomp/ee.h).

Uso: recomp.py SLUS_206.69 config/functions.csv saida/  [--por-arquivo N]
"""
import csv, os, struct, sys, collections, bisect
import rabbitizer
from elftools.elf.elffile import ELFFile

rabbitizer.config.toolchainTweaks_treatJAsUnconditionalBranch = False

# ------------------------------------------------------------------ ELF e funções
class Elf:
    def __init__(s, path):
        f = ELFFile(open(path, 'rb'))
        s.entry = f.header.e_entry
        s.segs = [(seg['p_vaddr'], seg.data()) for seg in f.iter_segments() if seg['p_type'] == 'PT_LOAD']
        s.text = []
        for sec in f.iter_sections():
            if sec['sh_flags'] & 4 and sec['sh_size']:   # SHF_EXECINSTR
                s.text.append((sec['sh_addr'], sec['sh_addr'] + sec['sh_size']))
    def word(s, a):
        for b, d in s.segs:
            if b <= a < b + len(d) - 3: return struct.unpack_from('<I', d, a - b)[0]
        return None
    def is_code(s, a): return any(lo <= a < hi for lo, hi in s.text)

ALT = {}          # entrada alternativa -> início da função que a contém

def load_funcs(path, elf):
    """funções do CSV + inícios achados por ponteiros nos dados (prólogo addiu sp) + lacunas de código."""
    orig = {}
    for r in csv.reader(open(path, encoding='utf-8', newline='')):
        if r and r[0].startswith('0x'):
            a, n = int(r[0], 16), int(r[1], 16)
            if n and elf.is_code(a): orig[a] = (n, r[2])
    starts = set(orig)
    # (a) ponteiros nos dados para um prólogo "addiu $sp, $sp, -N" fora do início de função
    for base, d in elf.segs:
        for off in range(0, len(d) - 3, 4):
            if elf.is_code(base + off): continue
            v = struct.unpack_from('<I', d, off)[0]
            if v & 3 or not elf.is_code(v) or v in starts: continue
            w = elf.word(v)
            if w is not None and (w >> 16) == 0x27BD and (w & 0x8000): starts.add(v)
            elif elf.word(v - 8) == 0x03E00008 or elf.word(v - 4) == 0 and elf.word(v - 12) == 0x03E00008: starts.add(v)   # logo após um "jr $ra": função folha apontada por tabela
    # (a2) prólogo logo depois de um salto incondicional (função que termina sem retornar)
    for lo, hi in elf.text:
        for v in range(lo + 8, hi, 4):
            w = elf.word(v)
            if w is None or (w >> 16) != 0x27BD or not (w & 0x8000) or v in starts: continue
            p = elf.word(v - 8)
            if p is None: continue
            if (p >> 26) in (2, 3) or p == 0x03E00008: starts.add(v)   # j, jal, jr ra
    # (a3) ponteiros para código montados no próprio código (lui + addiu/ori no mesmo registrador)
    for lo, hi in elf.text:
        last_lui = {}
        for v in range(lo, hi, 4):
            w = elf.word(v)
            if w is None: continue
            op = w >> 26
            if op == 0x0F: last_lui[(w >> 16) & 31] = ((w & 0xFFFF) << 16, v); continue
            if op in (0x09, 0x0D):   # addiu / ori
                rs, rt, imm = (w >> 21) & 31, (w >> 16) & 31, w & 0xFFFF
                if rs in last_lui and v - last_lui[rs][1] <= 32:
                    base = last_lui[rs][0]
                    t = (base + (imm - 0x10000 if (op == 0x09 and imm & 0x8000) else imm)) & 0xFFFFFFFF
                    if not (t & 3) and elf.is_code(t) and t not in starts:
                        prev = elf.word(t - 8)
                        if prev is not None and ((prev >> 26) in (2, 3) or prev == 0x03E00008 or elf.word(t - 4) == 0): starts.add(t)
    # (a4) entradas descobertas em execução (recomp/entradas.txt)
    ep = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'entradas.txt')
    if os.path.exists(ep):
        for l in open(ep, encoding='utf-8'):
            l = l.split('#')[0].strip()
            if l: starts.add(int(l, 16))
    # (b) lacunas: código que nenhuma função cobre
    covered = sorted((a, a + n) for a, (n, _) in orig.items())
    for lo, hi in elf.text:
        p = lo
        for a, e in covered:
            if e <= lo or a >= hi: continue
            if a > p:
                q = p
                while q < a and elf.word(q) == 0: q += 4   # pula preenchimento com zeros
                if q < a: starts.add(q)
            p = max(p, e)
        if p < hi:
            q = p
            while q < hi and elf.word(q) == 0: q += 4
            if q < hi: starts.add(q)
    # (c) dentro das lacunas, cada "jr $ra" + atraso termina uma função (funções folha sem prólogo)
    gap_starts = sorted(a for a in starts if a not in orig)
    allst = sorted(starts | set(orig))
    for a in gap_starts:
        k = bisect.bisect_right(allst, a)
        nxt = allst[k] if k < len(allst) else None
        sec_end = next(hi for lo, hi in elf.text if lo <= a < hi)
        end = min(nxt, sec_end) if nxt else sec_end
        v = a
        while v + 8 <= end:
            if elf.word(v) == 0x03E00008:
                q = v + 8
                while q < end and elf.word(q) == 0: q += 4
                if q < end: starts.add(q)
                v = q
            else: v += 4
    ends = {a: a + n for a, (n, _) in orig.items()}
    oa = sorted(orig)
    # um início achado por heurística DENTRO de uma função conhecida não a corta mais:
    # vira uma entrada alternativa (a função inteira é gerada de novo, começando por um goto)
    ALT.clear()
    for a in starts:
        if a in orig: continue
        j = bisect.bisect_right(oa, a) - 1
        if j >= 0 and oa[j] < a < ends[oa[j]]: ALT[a] = oa[j]
    order = sorted(a for a in starts if a not in ALT)
    fs = {}
    for k, a in enumerate(order):
        nxt = order[k + 1] if k + 1 < len(order) else None
        end = ends.get(a)
        if end is None:   # função nova: vai até o próximo início ou o fim da seção
            sec_end = next(hi for lo, hi in elf.text if lo <= a < hi)
            end = min(nxt, sec_end) if nxt else sec_end
        elif nxt is not None and nxt < end: end = nxt
        name = orig[a][1] if a in orig else 'func_%08X' % a
        fs[a] = (end - a, name)
    for a, b in list(ALT.items()):
        if a < b + fs[b][0]: fs[a] = (fs[b][0], 'func_%08X' % a)
        else:   # a função que "contém" já foi cortada antes: é uma função comum
            del ALT[a]
            k = bisect.bisect_right(order, a)
            nxt = order[k] if k < len(order) else ends[b]
            fs[a] = (min(nxt, ends[b]) - a, 'func_%08X' % a)
    return fs

# ------------------------------------------------------------------ geração de código
R = lambda n: 'c->r[%d].d' % n            # 64 bits baixos
RW = lambda n: 'c->r[%d].w' % n           # 32 bits baixos (com sinal)
RU = lambda n: 'c->r[%d].uw' % n          # 32 bits baixos (sem sinal)
RQ = lambda n: 'c->r[%d]' % n             # 128 bits
F = lambda n: 'c->f[%d]' % n
FU = lambda n: 'c->fu[%d]' % n

def sx32(expr): return '(int64_t)(int32_t)(%s)' % expr

class Func:
    def __init__(s, g, addr, size, name):
        s.g, s.size, s.name = g, size, name
        s.entry = addr
        s.addr = ALT.get(addr, addr)
        s.end = s.addr + size
        s.labels = set()
        s.lines = []
        s.unknown = collections.Counter()

    def inside(s, t): return s.addr <= t < s.end

    def insn(s, a):
        w = s.g.elf.word(a)
        if w is None: return None, None
        return w, rabbitizer.Instruction(w, vram=a, category=rabbitizer.InstrCategory.R5900)

    def jump_table_targets(s):
        return s.g.jtargets.get(s.addr, [])

    def gen(s):
        # 1ª passada: rótulos de desvio
        for a in range(s.addr, s.end, 4):
            w, i = s.insn(a)
            if i is None: continue
            if i.isBranch() or i.getOpcodeName() in ('b', 'j'):
                t = i.getBranchVramGeneric() if i.isBranch() else i.getInstrIndexAsVram()
                if s.inside(t): s.labels.add(t)
        for t in s.jump_table_targets(): s.labels.add(t)
        if s.entry != s.addr: s.labels.add(s.entry)
        # 2ª passada: código
        out = s.lines
        if s.entry != s.addr: out.append('goto L_%08X;   /* entrada alternativa */' % s.entry)
        a = s.addr
        skip = set()
        while a < s.end:
            if a in s.labels: out.append('L_%08X:;' % a)
            if a in skip: a += 4; continue
            w, i = s.insn(a)
            if i is None: out.append('/* %08X: fora do ELF */' % a); a += 4; continue
            if s.addr == 0x001D97C0 and a == 0x001DA05C:
                # SLUS-20669: scale the local displacement before position and collision processing.
                out.append('mod_scale_player_step(c->r[17].uw, c->r[29].uw);')
            if s.addr == 0x001D7C64 and a == 0x001D7F60:
                # Keep the weapon up for PC W/S. Reload, cutscene and release requests retain their own checks.
                out.append('if (mod_keep_shoulder_aim(c->r[16].uw)) c->r[4].d = 0;')
            op = i.getOpcodeName()
            if s.has_delay(op):
                skip.add(a + 4)
                s.emit_branch(a, w, i, op)
            else:
                s.emit(a, w, i, op)
                if a == 0x0021D040:
                    # Merge native PC map and inventory requests into the gameplay dispatcher.
                    out.append('c->r[6].uw |= pc_menu_abre_consume();')
            a += 4
        if s.end in s.g.starts: out.append('%s return;   /* queda para a próxima função */' % s.g.call(s.end))
        else: out.append('return;')
        return out

    @staticmethod
    def has_delay(op):
        return op in ('b', 'j', 'jal', 'jr', 'jalr', 'beq', 'bne', 'beqz', 'bnez', 'blez', 'bgtz', 'bltz', 'bgez',
                      'beql', 'bnel', 'beqzl', 'bnezl', 'blezl', 'bgtzl', 'bltzl', 'bgezl', 'bltzal', 'bgezal',
                      'bc1t', 'bc1f', 'bc1tl', 'bc1fl', 'bc0t', 'bc0f', 'bc2t', 'bc2f', 'bal')

    def delay_code(s, a):
        w, i = s.insn(a + 4)
        if i is None: return ''
        op = i.getOpcodeName()
        if s.has_delay(op): return '/* desvio no atraso */'
        saved, s.lines = s.lines, []
        s.emit(a + 4, w, i, op)
        code, s.lines = s.lines, saved
        return ' '.join(code)

    def goto_or_tail(s, t, depth=0):
        if s.inside(t): return 'goto L_%08X;' % t
        if t not in s.g.starts and depth < 3:
            inl = s.inline_tail(t, depth)
            if inl is not None: return inl
        return '%s return;' % s.g.call(t)

    def inline_tail(s, t, depth):
        """copia um trecho final compartilhado (ex.: epílogo de outra função) até o retorno."""
        saved, s.lines = s.lines, []
        a = t
        try:
            for _ in range(48):
                w, i = s.insn(a)
                if i is None: return None
                op = i.getOpcodeName()
                if s.has_delay(op):
                    rs = (w >> 21) & 31
                    if op == 'jr' and rs == 31:
                        d = s.delay_code(a); s.lines.append('%s return;' % d); return '{ ' + ' '.join(s.lines) + ' }'
                    if op in ('j', 'b'):
                        tt = i.getInstrIndexAsVram() if op == 'j' else i.getBranchVramGeneric()
                        d = s.delay_code(a); s.lines.append('%s %s' % (d, s.goto_or_tail(tt, depth + 1))); return '{ ' + ' '.join(s.lines) + ' }'
                    return None
                s.emit(a, w, i, op)
                a += 4
            return None
        finally:
            s.lines = saved

    def emit_branch(s, a, w, i, op):
        rs, rt = (w >> 21) & 31, (w >> 16) & 31
        d = s.delay_code(a)
        o = s.lines.append
        if op in ('j', 'b'):
            t = i.getInstrIndexAsVram() if op == 'j' else i.getBranchVramGeneric()
            o('{ %s %s }' % (d, s.goto_or_tail(t))); return
        if op in ('jal', 'bal', 'bgezal', 'bltzal'):
            t = i.getInstrIndexAsVram() if op == 'jal' else i.getBranchVramGeneric()
            cond = {'bgezal': '%s >= 0' % R(rs), 'bltzal': '%s < 0' % R(rs)}.get(op)
            body = '%s = 0x%X; %s %s' % (R(31), a + 8, d, s.g.call(t))
            o('{ %s }' % body if not cond else '{ int64_t t_ = %s; %s = 0x%X; %s if (%s) { %s } }' % (R(rs), R(31), a + 8, d, cond.replace(R(rs), 't_'), s.g.call(t)))
            return
        if op == 'jr':
            if rs == 31: o('{ %s return; }' % d); return
            tg = s.jump_table_targets()
            sw = ' '.join('case 0x%X: goto L_%08X;' % (t, t) for t in sorted(set(tg)))
            o('{ uint32_t t_ = %s; %s switch (t_) { %s default: ee_call(c, t_); return; } }' % (RU(rs), d, sw))
            return
        if op == 'jalr':
            rd = (w >> 11) & 31
            o('{ uint32_t t_ = %s; %s = 0x%X; %s ee_call(c, t_); }' % (RU(rs), R(rd), a + 8, d)); return
        conds = {
            'beq': '%s == %s' % (R(rs), R(rt)), 'bne': '%s != %s' % (R(rs), R(rt)),
            'beqz': '%s == 0' % R(rs), 'bnez': '%s != 0' % R(rs),
            'blez': '(int64_t)%s <= 0' % R(rs), 'bgtz': '(int64_t)%s > 0' % R(rs),
            'bltz': '(int64_t)%s < 0' % R(rs), 'bgez': '(int64_t)%s >= 0' % R(rs),
            'bc1t': 'c->fcc', 'bc1f': '!c->fcc', 'bc0t': '1', 'bc0f': '0', 'bc2t': '0', 'bc2f': '1',
        }
        likely = op.endswith('l') and op[:-1] in conds
        base = op[:-1] if likely else op
        if base not in conds:
            o('ee_unknown(c, 0x%X, "%s");' % (a, op)); s.unknown[op] += 1; return
        t = i.getBranchVramGeneric()
        if likely:
            o('if (%s) { %s %s }' % (conds[base], d, s.goto_or_tail(t)))
        else:
            o('{ int c_ = %s; %s if (c_) { %s } }' % (conds[base], d, s.goto_or_tail(t)))

    # ------------------------------------------------------------ instruções comuns
    def emit(s, a, w, i, op):
        rs, rt, rd, sa = (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31
        imm = w & 0xFFFF
        simm = imm - 0x10000 if imm & 0x8000 else imm
        o = s.lines.append
        def setr(r, expr):
            if r: o('%s = %s;' % (R(r), expr))
        ea = '(uint32_t)(%s + %d)' % (RU(rs), simm)
        ft, fs, fd = rt, rd, sa
        if op == 'nop' or op in ('sync', 'sync.p', 'pref', 'cache', 'ei', 'di', 'sync.l'): return
        if op in ('addiu', 'addi'): setr(rt, sx32('%s + %d' % (RU(rs), simm)))
        elif op in ('daddiu', 'daddi'): setr(rt, '%s + %d' % (R(rs), simm))
        elif op in ('addu', 'add'): setr(rd, sx32('%s + %s' % (RU(rs), RU(rt))))
        elif op in ('subu', 'sub'): setr(rd, sx32('%s - %s' % (RU(rs), RU(rt))))
        elif op in ('daddu', 'dadd'): setr(rd, '%s + %s' % (R(rs), R(rt)))
        elif op in ('dsubu', 'dsub'): setr(rd, '%s - %s' % (R(rs), R(rt)))
        elif op == 'negu': setr(rd, sx32('0u - %s' % RU(rt)))
        elif op == 'move': setr(rd, R(rs))
        elif op == 'lui': setr(rt, '%d' % (simm << 16))
        elif op == 'ori': setr(rt, '%s | 0x%X' % (R(rs), imm))
        elif op == 'andi': setr(rt, '%s & 0x%X' % (R(rs), imm))
        elif op == 'xori': setr(rt, '%s ^ 0x%X' % (R(rs), imm))
        elif op == 'or': setr(rd, '%s | %s' % (R(rs), R(rt)))
        elif op == 'and': setr(rd, '%s & %s' % (R(rs), R(rt)))
        elif op == 'xor': setr(rd, '%s ^ %s' % (R(rs), R(rt)))
        elif op == 'nor': setr(rd, '~(%s | %s)' % (R(rs), R(rt)))
        elif op == 'slt': setr(rd, '(int64_t)%s < (int64_t)%s' % (R(rs), R(rt)))
        elif op == 'sltu': setr(rd, '(uint64_t)%s < (uint64_t)%s' % (R(rs), R(rt)))
        elif op == 'slti': setr(rt, '(int64_t)%s < %d' % (R(rs), simm))
        elif op == 'sltiu': setr(rt, '(uint64_t)%s < (uint64_t)(int64_t)%d' % (R(rs), simm))
        elif op == 'sll': setr(rd, sx32('%s << %d' % (RU(rt), sa)))
        elif op == 'srl': setr(rd, sx32('%s >> %d' % (RU(rt), sa)))
        elif op == 'sra': setr(rd, '(int64_t)(%s >> %d)' % (RW(rt), sa))
        elif op == 'sllv': setr(rd, sx32('%s << (%s & 31)' % (RU(rt), RU(rs))))
        elif op == 'srlv': setr(rd, sx32('%s >> (%s & 31)' % (RU(rt), RU(rs))))
        elif op == 'srav': setr(rd, '(int64_t)(%s >> (%s & 31))' % (RW(rt), RU(rs)))
        elif op == 'dsll': setr(rd, '%s << %d' % (R(rt), sa))
        elif op == 'dsrl': setr(rd, '(uint64_t)%s >> %d' % (R(rt), sa))
        elif op == 'dsra': setr(rd, '(int64_t)%s >> %d' % (R(rt), sa))
        elif op == 'dsll32': setr(rd, '%s << %d' % (R(rt), sa + 32))
        elif op == 'dsrl32': setr(rd, '(uint64_t)%s >> %d' % (R(rt), sa + 32))
        elif op == 'dsra32': setr(rd, '(int64_t)%s >> %d' % (R(rt), sa + 32))
        elif op == 'dsllv': setr(rd, '%s << (%s & 63)' % (R(rt), RU(rs)))
        elif op == 'dsrlv': setr(rd, '(uint64_t)%s >> (%s & 63)' % (R(rt), RU(rs)))
        elif op == 'dsrav': setr(rd, '(int64_t)%s >> (%s & 63)' % (R(rt), RU(rs)))
        elif op == 'movn': o('if (%s != 0) %s' % (R(rt), ('%s = %s;' % (R(rd), R(rs))) if rd else ';'))
        elif op == 'movz': o('if (%s == 0) %s' % (R(rt), ('%s = %s;' % (R(rd), R(rs))) if rd else ';'))
        elif op in ('mult', 'multu', 'mult1', 'multu1'):
            p = '1' if op.endswith('1') else ''
            u = 'u' in op
            o('{ %s p_ = (%s)%s * (%s)%s; c->lo%s = (int64_t)(int32_t)p_; c->hi%s = (int64_t)(int32_t)(p_ >> 32); %s }' % (
                'uint64_t' if u else 'int64_t', 'uint64_t' if u else 'int64_t', RU(rs) if u else RW(rs),
                'uint64_t' if u else 'int64_t', RU(rt) if u else RW(rt), p, p,
                ('%s = c->lo%s;' % (R(rd), p)) if rd else ''))
        elif op in ('madd', 'madd1', 'maddu', 'maddu1'):
            p = '1' if op.endswith('1') else ''
            o('{ int64_t acc_ = (int64_t)(((uint64_t)(uint32_t)c->hi%s << 32) | (uint32_t)c->lo%s) + (int64_t)%s * (int64_t)%s; c->lo%s = (int64_t)(int32_t)acc_; c->hi%s = (int64_t)(int32_t)(acc_ >> 32); %s }' % (
                p, p, RW(rs), RW(rt), p, p, ('%s = c->lo%s;' % (R(rd), p)) if rd else ''))
        elif op in ('div', 'div1', 'divu', 'divu1'):
            p = '1' if op.endswith('1') else ''
            if 'u' in op:
                o('if (%s) { c->lo%s = (int64_t)(int32_t)(%s / %s); c->hi%s = (int64_t)(int32_t)(%s %% %s); }' % (RU(rt), p, RU(rs), RU(rt), p, RU(rs), RU(rt)))
            else:
                o('if (%s && !(%s == INT32_MIN && %s == -1)) { c->lo%s = %s / %s; c->hi%s = %s %% %s; }' % (RW(rt), RW(rs), RW(rt), p, RW(rs), RW(rt), p, RW(rs), RW(rt)))
        elif op in ('mfhi', 'mflo', 'mfhi1', 'mflo1'): setr(rd, 'c->' + op[2:])
        elif op in ('mthi', 'mtlo', 'mthi1', 'mtlo1'): o('c->%s = %s;' % (op[2:], R(rs)))
        elif op == 'mfsa': setr(rd, 'c->sa')
        elif op == 'mtsa': o('c->sa = %s;' % R(rs))
        elif op == 'mtsab': o('c->sa = ((%s ^ %d) & 15) * 8;' % (RU(rs), simm & 15))
        elif op == 'mtsah': o('c->sa = ((%s ^ %d) & 7) * 16;' % (RU(rs), simm & 7))
        # ---- memória
        elif op == 'lb': setr(rt, '(int64_t)(int8_t)rd8(%s)' % ea)
        elif op == 'lbu': setr(rt, 'rd8(%s)' % ea)
        elif op == 'lh': setr(rt, '(int64_t)(int16_t)rd16(%s)' % ea)
        elif op == 'lhu': setr(rt, 'rd16(%s)' % ea)
        elif op == 'lw': setr(rt, '(int64_t)(int32_t)rd32(%s)' % ea)
        elif op == 'lwu': setr(rt, 'rd32(%s)' % ea)
        elif op == 'ld': setr(rt, 'rd64(%s)' % ea)
        elif op == 'lq': o('rd128(%s & ~15u, &%s);' % (ea, RQ(rt)) if rt else '')
        elif op == 'sb': o('wr8(%s, (uint8_t)%s);' % (ea, R(rt)))
        elif op == 'sh': o('wr16(%s, (uint16_t)%s);' % (ea, R(rt)))
        elif op == 'sw': o('wr32(%s, (uint32_t)%s);' % (ea, R(rt)))
        elif op == 'sd': o('wr64(%s, %s);' % (ea, R(rt)))
        elif op == 'sq': o('wr128(%s & ~15u, &%s);' % (ea, RQ(rt)))
        elif op in ('lwl', 'lwr', 'ldl', 'ldr'):
            if rt: o('%s = ee_%s(%s, %s);' % (R(rt), op, ea, R(rt)))
        elif op in ('swl', 'swr', 'sdl', 'sdr'): o('ee_%s(%s, %s);' % (op, ea, R(rt)))
        elif op == 'lwc1': o('%s = rd32(%s);' % (FU(ft), ea))
        elif op == 'swc1': o('wr32(%s, %s);' % (ea, FU(ft)))
        elif op == 'lqc2': o('rd128(%s & ~15u, (Reg128*)&c->vf[%d]); vf0_fix(c);' % (ea, ft))
        elif op == 'sqc2': o('wr128(%s & ~15u, (Reg128*)&c->vf[%d]);' % (ea, ft))
        # ---- sistema
        elif op == 'syscall': o('c->pc = 0x%X; ee_syscall(c);' % a)
        elif op == 'break': o('ee_break(c, 0x%X);' % a)
        elif op in ('mfc0',): setr(rt, 'ee_mfc0(c, %d)' % rd)
        elif op in ('mtc0',): o('ee_mtc0(c, %d, %s);' % (rd, R(rt)))
        elif op == 'eret': o('return;')
        # ---- FPU
        elif op == 'mtc1': o('%s = %s;' % (FU(fs), RU(rt)))
        elif op == 'mfc1': setr(rt, '(int64_t)(int32_t)%s' % FU(fs))
        elif op == 'ctc1': o('c->fcr31 = %s;' % RU(rt))
        elif op == 'cfc1': setr(rt, '(int64_t)(int32_t)c->fcr31')
        elif op == 'mov.s': o('%s = %s;' % (F(fd), F(fs)))
        elif op == 'add.s': o('%s = fclamp(%s + %s);' % (F(fd), F(fs), F(ft)))
        elif op == 'sub.s': o('%s = fclamp(%s - %s);' % (F(fd), F(fs), F(ft)))
        elif op == 'mul.s': o('%s = fclamp(%s * %s);' % (F(fd), F(fs), F(ft)))
        elif op == 'div.s': o('%s = fdiv(%s, %s);' % (F(fd), F(fs), F(ft)))
        elif op == 'neg.s': o('%s = -%s;' % (F(fd), F(fs)))
        elif op == 'abs.s': o('%s = fabsf(%s);' % (F(fd), F(fs)))
        elif op == 'sqrt.s': o('%s = sqrtf(fabsf(%s));' % (F(fd), F(ft)))
        elif op == 'rsqrt.s': o('%s = fdiv(%s, sqrtf(fabsf(%s)));' % (F(fd), F(fs), F(ft)))
        elif op == 'max.s': o('%s = fmaxf(%s, %s);' % (F(fd), F(fs), F(ft)))
        elif op == 'min.s': o('%s = fminf(%s, %s);' % (F(fd), F(fs), F(ft)))
        elif op == 'cvt.s.w': o('%s = (float)(int32_t)%s;' % (F(fd), FU(fs)))
        elif op == 'cvt.w.s': o('%s = (uint32_t)f2i(%s);' % (FU(fd), F(fs)))
        elif op == 'c.lt.s': o('c->fcc = %s < %s;' % (F(fs), F(ft)))
        elif op == 'c.le.s': o('c->fcc = %s <= %s;' % (F(fs), F(ft)))
        elif op == 'c.eq.s': o('c->fcc = %s == %s;' % (F(fs), F(ft)))
        elif op == 'c.f.s': o('c->fcc = 0;')
        elif op == 'mula.s': o('c->facc = %s * %s;' % (F(fs), F(ft)))
        elif op == 'adda.s': o('c->facc = %s + %s;' % (F(fs), F(ft)))
        elif op == 'suba.s': o('c->facc = %s - %s;' % (F(fs), F(ft)))
        elif op == 'madd.s': o('%s = fclamp(c->facc + %s * %s);' % (F(fd), F(fs), F(ft)))
        elif op == 'msub.s': o('%s = fclamp(c->facc - %s * %s);' % (F(fd), F(fs), F(ft)))
        elif op == 'madda.s': o('c->facc += %s * %s;' % (F(fs), F(ft)))
        elif op == 'msuba.s': o('c->facc -= %s * %s;' % (F(fs), F(ft)))
        # ---- COP2 (VU0 em modo macro) e MMI: em funções auxiliares
        elif op in ('qmfc2', 'qmfc2.ni', 'qmfc2.i'):
            if rt: o('memcpy(&%s, &c->vf[%d], 16);' % (RQ(rt), rd))
        elif op in ('qmtc2', 'qmtc2.ni', 'qmtc2.i'): o('memcpy(&c->vf[%d], &%s, 16); vf0_fix(c);' % (rd, RQ(rt)))
        elif op in ('cfc2', 'cfc2.ni', 'cfc2.i'): setr(rt, '(int64_t)(int32_t)vu0_cfc(c, %d)' % rd)
        elif op in ('ctc2', 'ctc2.ni', 'ctc2.i'): o('vu0_ctc(c, %d, %s);' % (rd, RU(rt)))
        elif op.startswith('v'): o('vu0_op(c, 0x%08X);' % w)
        elif op.startswith('p') or op in ('qfsrv', 'pmfhl.uw', 'pmfhl.lw', 'pmfhl.lh', 'pmfhl.sh', 'pmfhl.slw', 'pmthl.lw'):
            o('mmi_op(c, 0x%08X);' % w)
        elif op == 'c1' and (w & 0x3F) == 4 and ((w >> 21) & 31) == 16: o('%s = sqrtf(fabsf(%s));' % (F(fd), F(ft)))   # sqrt.s do EE
        elif op == 'c1': o('/* c1 desconhecida %08X */' % w); s.unknown[op] += 1
        else:
            o('ee_unknown(c, 0x%X, "%s");' % (a, op)); s.unknown[op] += 1


class Gen:
    def __init__(s, elf, funcs):
        s.elf, s.funcs = elf, funcs
        s.starts = set(funcs)
        s.jtargets = s.find_jump_tables()

    def call(s, t):
        if t in s.starts: return 'f_%08X(c);' % t
        return 'ee_call(c, 0x%X);' % t

    def find_jump_tables(s):
        """palavras nos dados que apontam para dentro de uma função = alvos de tabelas de salto."""
        starts = sorted(a for a in s.funcs if a not in ALT)
        res = collections.defaultdict(list)
        for base, d in s.elf.segs:
            for off in range(0, len(d) - 3, 4):
                v = struct.unpack_from('<I', d, off)[0]
                if not s.elf.is_code(v) or v & 3: continue
                if s.elf.is_code(base + off): continue
                k = bisect.bisect_right(starts, v) - 1
                if k < 0: continue
                fa = starts[k]
                if fa < v < fa + s.funcs[fa][0]: res[fa].append(v)
        return res


def main():
    elf_path, csv_path, outdir = sys.argv[1:4]
    per = 400
    if '--por-arquivo' in sys.argv: per = int(sys.argv[sys.argv.index('--por-arquivo') + 1])
    elf = Elf(elf_path)
    funcs = load_funcs(csv_path, elf)
    g = Gen(elf, funcs)
    hle = {}
    hp = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'hle.txt')
    for l in open(hp, encoding='utf-8'):
        l = l.split('#')[0].split()
        if len(l) == 2: hle[int(l[0], 16)] = l[1]
    os.makedirs(outdir, exist_ok=True)
    order = sorted(funcs)
    unknown = collections.Counter()
    decls = []
    for k in range(0, len(order), per):
        chunk = order[k:k + per]
        body = ['// gerado por recomp/recomp.py — não editar', '#include "ee.h"', '#include "funcs.h"', '']
        for a in chunk:
            size, name = funcs[a]
            if a in hle:
                body += ['// %s -> HLE %s' % (name, hle[a]), 'void hle_%s(Ctx* c);' % hle[a], 'void f_%08X(Ctx* c) { hle_%s(c); }' % (a, hle[a]), '']
                continue
            fn = Func(g, a, size, name)
            lines = fn.gen()
            unknown.update(fn.unknown)
            body.append('// %s' % name)
            body.append('void f_%08X(Ctx* c) {' % a)
            if a in ALT:
                body.append('    EE_TRACE(0x%08X);' % a)
                body += ['    ' + l for l in lines]
            else:
                body.append('    EE_TRACE(0x%08X); NATIVO_GANCHO(0x%08X); ABI_ENTER(0x%08X);' % (a, a, a))
                if a == 0x0020FEFC:  # first transition into the enemy death handler
                    body.append('    extern void journal_death(uint32_t); journal_death(c->r[4].uw);')
                if a == 0x00238388:  # SLUS-20669 shot consumption, preserves the success return
                    body.append('    if (mod_keep_ammo(c)) { ABI_EXIT; return; }')
                if a == 0x00210008:  # CActorEnemy::onMove: dev mode freezes enemies (mods.c mod_pula)
                    body.append('    if (mod_pula(c, 0x%08X)) { ABI_EXIT; return; }' % a)
                if a == 0x001528A4:
                    body.append('    if (mod_replace_gunsight(c)) { ABI_EXIT; return; }')
                elif name.startswith("CKzSprite_") and name.endswith("_vfunc_6"):
                    body.append('    if (mod_replace_hud(c, 0x%08X)) { ABI_EXIT; return; }' % a)
                body += ['    ' + l.replace('return;', 'ABI_EXIT; return;') for l in lines]
            body.append('}')
            body.append('')
        open(os.path.join(outdir, 'parte_%03d.c' % (k // per)), 'w', encoding='utf-8').write('\n'.join(body))
    hdr = ['// gerado por recomp/recomp.py', '#pragma once', '#include "ee.h"']
    hdr += ['void f_%08X(Ctx* c);' % a for a in order]
    open(os.path.join(outdir, 'funcs.h'), 'w', encoding='utf-8').write('\n'.join(hdr) + '\n')
    tab = ['// gerado por recomp/recomp.py', '#include "ee.h"', '#include "funcs.h"', 'const FuncEntry g_funcs[] = {']
    tab += ['    {0x%08X, 0x%X, f_%08X},' % (a, funcs[a][0], a) for a in order]
    tab += ['};', 'const int g_func_count = %d;' % len(order)]
    open(os.path.join(outdir, 'tabela.c'), 'w', encoding='utf-8').write('\n'.join(tab) + '\n')
    print('funções: %d, arquivos: %d, entrada: 0x%X' % (len(order), (len(order) + per - 1) // per, elf.entry))
    print('instruções sem tradução:', unknown.most_common(20))

if __name__ == '__main__':
    main()
