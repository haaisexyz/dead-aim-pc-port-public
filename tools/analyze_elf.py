#!/usr/bin/env python3
"""Analise do executavel SLUS_206.69 (Resident Evil: Dead Aim, NTSC-U).

Gera a base do projeto de descompilacao:
  config/functions.csv  - todas as funcoes encontradas: endereco, tamanho, nome, unidade
                          de compilacao (CU) e de onde veio a informacao
  config/symbols.txt    - simbolos no formato  nome = 0xENDERECO; // tamanho
  config/vtables.csv    - tabelas virtuais (classe, endereco, metodos)
  config/sections.csv   - secoes do ELF
  config/libs.txt       - bibliotecas da Sony identificadas pelas strings de versao

Fontes de informacao (em ordem de confianca):
  1. secoes .gnu.linkonce.t.<nome>  -> nome mangled real (GCC 2.9x) + limites exatos
  2. .eh_frame (FDEs)               -> limites exatos; cada CIE abre uma unidade de compilacao
  3. tabelas virtuais _vt$<classe>  -> nome da classe + indice do metodo virtual
  4. alvos de jal/j e ponteiros     -> inicio de funcoes sem FDE (codigo C / bibliotecas)

Uso: python3 tools/analyze_elf.py <SLUS_206.69> <pasta_de_saida_config>
"""
import bisect
import csv
import os
import struct
import sys

from elftools.elf.elffile import ELFFile

TEXT_LO, TEXT_HI = None, None


def read_eh_frame(elf):
    sec = elf.get_section_by_name('.eh_frame')
    data = sec.data()
    off, cu, out = 0, -1, []
    while off < len(data):
        ln = struct.unpack_from('<I', data, off)[0]
        if ln == 0:
            break
        cid = struct.unpack_from('<I', data, off + 4)[0]
        if cid == 0:
            cu += 1
        else:
            pc, rng = struct.unpack_from('<II', data, off + 8)
            out.append((pc, rng, cu))
        off += 4 + ln
    return out


def main():
    elf_path, out_dir = sys.argv[1], sys.argv[2]
    os.makedirs(out_dir, exist_ok=True)
    raw = open(elf_path, 'rb').read()
    elf = ELFFile(open(elf_path, 'rb'))

    sections = list(elf.iter_sections())
    exec_ranges = []  # (lo, hi) de todo codigo executavel do EE
    with open(os.path.join(out_dir, 'sections.csv'), 'w', newline='') as fp:
        w = csv.writer(fp)
        w.writerow(['nome', 'endereco', 'tamanho', 'offset_arquivo', 'tipo'])
        for s in sections:
            if not s.name:
                continue
            w.writerow([s.name, '0x%08X' % s['sh_addr'], '0x%X' % s['sh_size'], '0x%X' % s['sh_offset'], s['sh_type']])
            if (s['sh_flags'] & 4) and s['sh_addr'] and s.name != '.vutext':
                exec_ranges.append((s['sh_addr'], s['sh_addr'] + s['sh_size']))
    lo = min(a for a, _ in exec_ranges)
    hi = max(b for _, b in exec_ranges)

    load = [seg for seg in elf.iter_segments() if seg['p_type'] == 'PT_LOAD']

    def word(addr):
        for seg in load:
            if seg['p_vaddr'] <= addr < seg['p_vaddr'] + seg['p_filesz']:
                return struct.unpack_from('<I', raw, seg['p_offset'] + addr - seg['p_vaddr'])[0]
        return None

    def in_code(a):
        return lo <= a < hi and a % 4 == 0 and not (0x24c600 <= a < 0x24d600)

    funcs = {}  # addr -> dict

    def add(addr, size=None, name=None, cu=None, src=None):
        f = funcs.setdefault(addr, {'size': None, 'name': None, 'cu': None, 'src': set()})
        if size is not None and f['size'] is None:
            f['size'] = size
        if name and not f['name']:
            f['name'] = name
        if cu is not None and f['cu'] is None:
            f['cu'] = cu
        if src:
            f['src'].add(src)

    # 1. linkonce
    for s in sections:
        if s.name.startswith('.gnu.linkonce.t.'):
            add(s['sh_addr'], s['sh_size'], s.name[len('.gnu.linkonce.t.'):], src='linkonce')
    # 2. eh_frame
    for pc, rng, cu in read_eh_frame(elf):
        if in_code(pc):  # FDEs de funcoes descartadas pelo linker apontam para 0
            add(pc, rng, cu=cu, src='eh_frame')

    # 3. vtables. Layout GCC 2.9x sem thunks: entradas de 8 bytes {delta:16, indice:16, ponteiro:32}.
    #    Entrada 0 = funcao de RTTI (__tf<classe>); metodos virtuais a partir da entrada 1.
    vt_rows = []
    for s in sections:
        if s.name.startswith('.gnu.linkonce.d._vt$'):
            cls = s.name[len('.gnu.linkonce.d._vt$'):]
            data = s.data()
            methods = []
            for i in range(4, len(data) - 3, 8):
                methods.append(struct.unpack_from('<I', data, i)[0])
            import re as _re
            m = _re.match(r'(\d+)(.*)', cls)
            if m and int(m.group(1)) == len(m.group(2)):
                cls = m.group(2)
            vt_rows.append((cls, s['sh_addr'], methods))
            for idx, p in enumerate(methods):
                if idx == 0:
                    continue  # RTTI
                if in_code(p):
                    add(p, src='vtable')
                    f = funcs[p]
                    f.setdefault('vt', []).append('%s[%d]' % (cls, idx))

    # 3b. vtables em .data (classes cuja "key function" nao e inline): procura a entrada 0, que aponta
    #     para a funcao de RTTI __tf<Classe>, e le os pares {delta/indice, ponteiro} seguintes.
    tf_funcs = {s_['sh_addr']: s_.name[len('.gnu.linkonce.t.__tf'):] for s_ in sections
                if s_.name.startswith('.gnu.linkonce.t.__tf')}
    linkonce_vt_addrs = {a for _, a, _ in vt_rows}
    data_sec = elf.get_section_by_name('.data')
    dd, dbase = data_sec.data(), data_sec['sh_addr']
    for i in range(0, len(dd) - 8, 4):
        ent, ptr = struct.unpack_from('<II', dd, i)
        if ent != 0 or ptr not in tf_funcs or (dbase + i) in linkonce_vt_addrs:
            continue
        cls = tf_funcs[ptr]
        import re as _re4
        m4 = _re4.match(r'(\d+)(.*)', cls)
        if m4 and int(m4.group(1)) == len(m4.group(2)):
            cls = m4.group(2)
        if any(c == cls for c, _, _ in vt_rows):
            continue
        methods = [ptr]
        j = i + 8
        while j + 8 <= len(dd):
            meta, fp_ = struct.unpack_from('<II', dd, j)
            if not in_code(fp_) or (meta & 0xFFFF) != 0:
                break
            methods.append(fp_)
            j += 8
        vt_rows.append((cls, dbase + i, methods))
        for idx, p_ in enumerate(methods):
            if idx and in_code(p_):
                add(p_, src='vtable')
                funcs[p_].setdefault('vt', []).append('%s[%d]' % (cls, idx))

    # 4. varredura de jal / j e de ponteiros para codigo nos dados
    for s in sections:
        if not ((s['sh_flags'] & 4) and s['sh_addr']) or s.name == '.vutext':
            continue
        d = s.data()
        base = s['sh_addr']
        for i in range(0, len(d) - 3, 4):
            ins = struct.unpack_from('<I', d, i)[0]
            op = ins >> 26
            if op == 3:  # jal
                tgt = ((base + i) & 0xF0000000) | ((ins & 0x03FFFFFF) << 2)
                if in_code(tgt):
                    add(tgt, src='jal')
    for s in sections:
        if s.name in ('.data', '.rodata', '.sdata') or s.name.startswith('.gnu.linkonce.d.'):
            d = s.data()
            for i in range(0, len(d) - 3, 4):
                p = struct.unpack_from('<I', d, i)[0]
                if in_code(p) and p in funcs:
                    funcs[p]['src'].add('ptr')

    # inicio do programa
    add(elf.header['e_entry'], name='_start', src='entry')

    # Tamanhos que faltam: ate a proxima funcao conhecida, sem passar do fim da secao
    starts = sorted(funcs)
    sec_ends = sorted(b for _, b in exec_ranges)
    for i, a in enumerate(starts):
        f = funcs[a]
        if f['size'] is None:
            nxt = starts[i + 1] if i + 1 < len(starts) else hi
            end_sec = sec_ends[bisect.bisect_right(sec_ends, a)] if bisect.bisect_right(sec_ends, a) < len(sec_ends) else hi
            f['size'] = min(nxt, end_sec) - a

    # Divide blocos sem limite exato (sem FDE/linkonce) depois de um 'jr $ra' + delay slot quando nenhum
    # desvio da propria funcao salta para alem desse ponto: o que vem depois e outra funcao, chamada
    # so por ponteiro (jalr) ou nunca chamada.
    def split_after_return(a, size):
        cuts = []
        far = a
        for off in range(0, size - 4, 4):
            pc = a + off
            ins = word(pc)
            op = ins >> 26
            if op in (4, 5, 6, 7, 20, 21, 22, 23) or (op == 1 and ((ins >> 16) & 0x1F) in (0, 1, 2, 3, 16, 17, 18, 19)):
                simm = ins & 0xFFFF
                simm = simm - 0x10000 if simm & 0x8000 else simm
                far = max(far, pc + 4 + simm * 4)
            if op == 2:  # j dentro da propria funcao (switch/loop)
                tgt = (pc & 0xF0000000) | ((ins & 0x03FFFFFF) << 2)
                if a <= tgt < a + size:
                    far = max(far, tgt)
            if ins == 0x03E00008:  # jr $ra
                nxt = pc + 8
                if nxt < a + size and far < nxt:
                    while nxt < a + size and word(nxt) == 0:
                        nxt += 4  # alinhamento
                    if nxt < a + size:
                        cuts.append(nxt)
        return cuts

    exact = {a for a, f in funcs.items() if f['src'] & {'eh_frame', 'linkonce'}}
    for a in sorted(funcs):
        if a in exact:
            continue
        f = funcs[a]
        cuts = split_after_return(a, f['size'])
        if cuts:
            bounds = [a] + cuts + [a + f['size']]
            f['size'] = bounds[1] - a
            for lo_, hi_ in zip(bounds[1:], bounds[2:]):
                if lo_ not in funcs:
                    funcs[lo_] = {'size': hi_ - lo_, 'name': None, 'cu': None, 'src': {'apos_retorno'}}
    starts = sorted(funcs)

    # CU para funcoes sem FDE (funcoes folha nao geram FDE): se as funcoes com CU imediatamente antes e
    # depois sao da mesma CU, a do meio tambem e (o linker mantem cada .o contiguo em .text).
    seq = [a for a in starts if a < 0x0023EE08]
    known = [(i, funcs[a]['cu']) for i, a in enumerate(seq) if funcs[a]['cu'] is not None and 'linkonce' not in funcs[a]['src']]
    for (i0, c0), (i1, c1) in zip(known, known[1:]):
        if c0 == c1:
            for j in range(i0 + 1, i1):
                if funcs[seq[j]]['cu'] is None:
                    funcs[seq[j]]['cu'] = c0
                    funcs[seq[j]]['src'].add('cu_por_posicao')

    # Hierarquia de classes pelo RTTI: a funcao __tf<Classe> chama __tf<Base> de cada classe base.
    tf_by_addr = {a: f['name'][4:] for a, f in funcs.items() if f['name'] and f['name'].startswith('__tf')}
    import re as _re3

    def demangle_cls(m):
        mm = _re3.match(r'(\d+)(.*)', m)
        return mm.group(2)[:int(mm.group(1))] if mm else m
    parents = {}
    for a, mangled in tf_by_addr.items():
        cls = demangle_cls(mangled)
        sz = funcs[a]['size']
        for off in range(0, sz, 4):
            ins = word(a + off)
            if ins >> 26 == 3:
                tgt = ((a + off) & 0xF0000000) | ((ins & 0x03FFFFFF) << 2)
                if tgt in tf_by_addr and tgt != a:
                    parents.setdefault(cls, []).append(demangle_cls(tf_by_addr[tgt]))

    def ancestors(cls):
        out, todo = set(), [cls]
        while todo:
            c = todo.pop()
            for p_ in parents.get(c, []):
                if p_ not in out:
                    out.add(p_)
                    todo.append(p_)
        return out

    # Nomes de metodos virtuais por heranca: se uma classe ANCESTRAL tem nome real no slot k,
    # o metodo do slot k da classe derivada tem o mesmo nome:  <metodo>__<len><Classe>  ('herdado').
    vt_by_cls = {cls: methods for cls, _, methods in vt_rows}
    for cls, _, methods in vt_rows:
        anc = ancestors(cls)
        for k, p in enumerate(methods):
            if k == 0 or not in_code(p) or funcs[p]['name']:
                continue
            meth = None
            for base in anc:
                bm = vt_by_cls.get(base)
                if bm and k < len(bm) and in_code(bm[k]):
                    n = funcs.get(bm[k], {}).get('name')
                    if n and '__' in n and not n.startswith('_'):
                        meth = n
                        break
            if not meth:
                # outra classe derivada do mesmo ancestral A usa, no slot k, o metodo de A em si
                # (ex.: CTaskSound[2] = Draw__5CTask), entao o slot k e "Draw" em toda a familia de A.
                for ycls, _, ymeth in vt_rows:
                    if k >= len(ymeth) or not in_code(ymeth[k]):
                        continue
                    n = funcs.get(ymeth[k], {}).get('name')
                    if not n or '__' not in n or n.startswith('_'):
                        continue
                    owner = demangle_cls(n.split('__', 1)[1].lstrip('C')) if False else None
                    mm = _re3.match(r'[^_].*?__(?:C)?(\d+)([A-Za-z_]\w*)', n)
                    if not mm:
                        continue
                    a_cls = mm.group(2)[:int(mm.group(1))]
                    if a_cls in anc and (a_cls == ycls or a_cls in ancestors(ycls)):
                        meth = n
                        break
            if meth:
                # troca a classe no nome mangled mantendo os parametros: Execute__5CTaski -> Execute__9CTaskGamei
                mm = _re3.match(r'(.+?)__(C?)(\d+)(.*)', meth)
                if mm and len(mm.group(4)) >= int(mm.group(3)):
                    funcs[p]['name'] = '%s__%s%d%s%s' % (mm.group(1), mm.group(2), len(cls), cls, mm.group(4)[int(mm.group(3)):])
                else:
                    funcs[p]['name'] = '%s__%d%s' % (meth.split('__')[0], len(cls), cls)
                funcs[p]['src'].add('herdado')

    with open(os.path.join(out_dir, 'classes.csv'), 'w', newline='') as fp:
        w = csv.writer(fp)
        w.writerow(['classe', 'bases', 'ancestrais'])
        for cls in sorted(set(list(parents) + [demangle_cls(m) for m in tf_by_addr.values()])):
            w.writerow([cls, ' '.join(parents.get(cls, [])), ' '.join(sorted(ancestors(cls)))])

    # nomes dados a mao tem prioridade
    manual = os.path.join(out_dir, 'symbols_manual.txt')
    if os.path.isfile(manual):
        import re as _re2
        for line in open(manual, encoding='utf-8'):
            m = _re2.match(r'\s*([^\s=/]+)\s*=\s*0x([0-9A-Fa-f]+)', line)
            if m and int(m.group(2), 16) in funcs:
                funcs[int(m.group(2), 16)]['name'] = m.group(1)
                funcs[int(m.group(2), 16)]['src'].add('manual')

    rows = []
    for a in starts:
        f = funcs[a]
        name = f['name']
        if not name and f.get('vt'):
            cls, idx = f['vt'][0].split('[')
            name = '%s_vfunc_%s' % (cls, idx.rstrip(']'))
        if not name:
            name = 'func_%08X' % a
        rows.append((a, f['size'], name, f['cu'], '+'.join(sorted(f['src'])), ' '.join(f.get('vt', []))))

    with open(os.path.join(out_dir, 'functions.csv'), 'w', newline='') as fp:
        w = csv.writer(fp)
        w.writerow(['endereco', 'tamanho', 'nome', 'cu', 'fontes', 'vtables'])
        for a, sz, name, cu, src, vt in rows:
            w.writerow(['0x%08X' % a, '0x%X' % sz, name, '' if cu is None else cu, src, vt])

    with open(os.path.join(out_dir, 'symbols.txt'), 'w') as fp:
        fp.write('// Gerado por tools/analyze_elf.py - nao editar a mao; nomes manuais vao em config/symbols_manual.txt\n')
        for a, sz, name, cu, src, vt in rows:
            fp.write('%s = 0x%08X; // size:0x%X\n' % (name, a, sz))

    with open(os.path.join(out_dir, 'vtables.csv'), 'w', newline='') as fp:
        w = csv.writer(fp)
        w.writerow(['classe', 'endereco', 'entradas'])
        for cls, addr, methods in vt_rows:
            w.writerow([cls, '0x%08X' % addr, ' '.join('0x%08X' % m for m in methods)])

    libs = sorted(set(x.decode('latin1') for x in __import__('re').findall(rb'PsII[a-z0-9 ]{4,16}', raw)))
    with open(os.path.join(out_dir, 'libs.txt'), 'w') as fp:
        fp.write('\n'.join(libs) + '\n')

    named = sum(1 for r in rows if not r[2].startswith('func_'))
    covered = sum(r[1] for r in rows)
    print('funcoes: %d  com nome: %d  bytes cobertos: 0x%X  CUs (eh_frame): %d  vtables: %d' % (
        len(rows), named, covered, max((r[3] or 0) for r in rows) + 1, len(vt_rows)))


if __name__ == '__main__':
    main()
