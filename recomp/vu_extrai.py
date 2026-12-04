#!/usr/bin/env python3
# vu_extrai.py — microprogramas do VU1/VU0 tirados do próprio executável do jogo (SLUS_206.69), sem jogar.
# O jogo envia o microcódigo ao VU pelo VIF (comando MPG) a partir de pacotes que estão no executável. Este
# script acha esses comandos, monta as imagens da memória de programa como o jogo as deixa e grava no mesmo
# formato da coleta (vu1_<hash>.bin: entrada + 16 KB de código), para o vu1_tradutor.py traduzir já no
# primeiro build. Antes, uma instalação nova rodava o VU1 interpretado (o jogo a ~40 FPS) até o jogo coletar
# os programas e o launcher recompilar.
#   - pacote: comandos MPG vizinhos no arquivo (o que o jogo envia de uma vez);
#   - imagem: cada pacote sozinho, e o pacote residente (sub-rotinas em 0x000-0x1FF) com cada pacote de
#     programa (0x200 em diante), como os programas do jogo ficam na memória;
#   - entradas: as que o jogo chama (0, 2, 4, 8, 512) e o começo de cada pacote.
# Uma imagem só vale se todo o código alcançável a partir da entrada vier dos pacotes (memória nunca escrita
# conta como zero). Medido nas coletas: 23 das 25 variantes que o jogo usa saem iguais, sem jogar.
# O código nativo só é usado quando a memória do VU tem exatamente essas palavras (vu1_nat_rt.c), então uma
# imagem que o jogo nunca monta só ocupa espaço.
# Uso: vu_extrai.py SLUS_206.69 pasta_saida [--vu0]       Port nativo do Dead Aim por haaisexyz.
import sys, os, struct, hashlib

VU0 = '--vu0' in sys.argv
MASK = 511 if VU0 else 2047
CODE = 4096 if VU0 else 16384
PFX = 'vu0' if VU0 else 'vu1'
ENTRADAS = {0, 2, 4, 8} if VU0 else {0, 2, 4, 8, 512}
Z = bytes(8)


def carrega_tradutor():
    # reach() do tradutor: o mesmo alcance que decide a variante nativa
    p = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'vu1_tradutor.py')
    src = open(p, encoding='utf-8').read().replace('\nmain()\n', '\n')
    argv = sys.argv
    sys.argv = [argv[0], 'x', 'y'] + (['--vu0'] if VU0 else [])
    g = {'__name__': 'vu1_tradutor'}
    exec(compile(src, p, 'exec'), g)
    sys.argv = argv
    return g['reach']


def blocos(elf):
    out = []
    for i in range(0, len(elf) - 8, 4):
        w = struct.unpack_from('<I', elf, i)[0]
        if (w >> 24) & 0x7F != 0x4A or (i + 4) % 8:   # MPG; os dados vêm alinhados a 64 bits
            continue
        num = (w >> 16) & 0xFF or 256
        addr = w & 0xFFFF
        if addr > MASK or addr + num > MASK + 1:
            continue
        d = elf[i + 4:i + 4 + num * 8]
        if len(d) == num * 8:
            out.append((i, addr, num, d))
    return out


def pacotes(bl):
    pk = []
    for b in sorted(bl):
        if pk and b[0] - (pk[-1][-1][0] + 4 + pk[-1][-1][2] * 8) <= 64:
            pk[-1].append(b)
        else:
            pk.append([b])
    return pk


def imagem(pk):
    img = bytearray(CODE)
    cov = set()
    for _, addr, num, d in pk:
        img[addr * 8:addr * 8 + num * 8] = d
        cov.update(range(addr, addr + num))
    return bytes(img), cov


def main():
    if len(sys.argv) < 3:
        print('uso: vu_extrai.py SLUS_206.69 pasta_saida [--vu0]', file=sys.stderr)
        return 1
    reach = carrega_tradutor()
    elf = open(sys.argv[1], 'rb').read()
    saida = sys.argv[2]
    os.makedirs(saida, exist_ok=True)
    pk = pacotes(blocos(elf))
    residentes = [p for p in pk if {b[1] for b in p} >= {0, 0x100}] if not VU0 else []
    programas = [p for p in pk if any(b[1] >= 512 for b in p)] if not VU0 else []
    vistos = {}

    def junta(img, cov, entradas, zeros):
        for e in entradas:
            if e not in cov:
                continue
            r = reach(img, e)
            if zeros:
                if any(a not in cov and img[a * 8:a * 8 + 8] != Z for a in r):
                    continue
            elif not all(a in cov for a in r):
                continue
            vistos.setdefault((e, tuple((a, img[a * 8:a * 8 + 8]) for a in r)), (e, img))

    for p in pk:
        img, cov = imagem(p)
        junta(img, cov, ENTRADAS | {p[0][1]}, False)
    for L in residentes:
        for P in programas:
            img, cov = imagem(L + P)
            junta(img, cov, ENTRADAS, True)
    for f in os.listdir(saida):   # a pasta é só deste script: refeita a cada build
        if f.startswith(PFX + '_') and f.endswith('.bin'):
            os.remove(os.path.join(saida, f))
    pares = 0
    for key, (e, img) in vistos.items():
        dado = struct.pack('<I', e) + img
        nome = '%s_%s.bin' % (PFX, hashlib.sha1(dado).hexdigest()[:16])
        open(os.path.join(saida, nome), 'wb').write(dado)
        pares += len(key[1])
    print('%s: %d microprogramas tirados do executável (%d pacotes, %d pares de instruções)' % (PFX.upper(), len(vistos), len(pk), pares), file=sys.stderr)
    return 0


if __name__ == '__main__':
    sys.exit(main())
