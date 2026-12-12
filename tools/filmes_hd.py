#!/usr/bin/env python3
"""Gera o pacote HD dos filmes (mods/movies/<setor>.mp4) a partir da ISO do próprio jogador.

1. acha os 30 filmes nos MOVIE*.BIN pelo cabeçalho do fluxo (pack + system header no início de um setor);
2. decodifica cada um quadro a quadro (ffmpeg), amplia 3x por IA (Real-ESRGAN ncnn-vulkan, realesr-animevideov3);
3. regrava em H.264 com o MESMO número de quadros: o port escolhe o quadro pela contagem da IPU.

Uso: python tools/filmes_hd.py --iso "<jogo.iso>" --esrgan <pasta do realesrgan-ncnn-vulkan> [--saida mods/movies]
     [--so SETOR ...] [--modelo realesr-animevideov3] [--escala 3]
Na RTX 4060: ~0,05 s por quadro, ~45 min para os 51 mil quadros. Filmes já gerados são pulados."""
import argparse, json, os, shutil, struct, subprocess, sys, tempfile, time

SETOR = 2048


def arquivos_iso(f):
    """{NOME: (lba, tamanho)} da raiz da ISO 9660."""
    f.seek(16 * SETOR + 156); r = f.read(34)
    lba, tam = struct.unpack_from('<I', r, 2)[0], struct.unpack_from('<I', r, 10)[0]
    f.seek(lba * SETOR); d = f.read(tam); i = 0; out = {}
    while i < len(d):
        n = d[i]
        if n == 0: i = (i // SETOR + 1) * SETOR; continue
        nl = d[i + 32]; nome = d[i + 33:i + 33 + nl].decode('latin1').split(';')[0]
        out[nome] = (struct.unpack_from('<I', d, i + 2)[0], struct.unpack_from('<I', d, i + 10)[0]); i += n
    return out


def filmes(f):
    """[(setor de início, setor de fim)] de cada fluxo de vídeo."""
    arq = arquivos_iso(f); res = []
    for nome in ('MOVIE0UC.BIN', 'MOVIE1UC.BIN'):
        lba, tam = arq[nome]; ns = (tam + SETOR - 1) // SETOR; ini = []
        for b in range(0, ns, 512):
            f.seek((lba + b) * SETOR); d = f.read(512 * SETOR)
            for k in range(0, len(d), SETOR):
                if b + k // SETOR < ns and d[k:k + 4] == b'\0\0\1\xba' and d[k + 14:k + 18] == b'\0\0\1\xbb': ini.append(lba + b + k // SETOR)
        res += [(s, ini[i + 1] if i + 1 < len(ini) else lba + ns) for i, s in enumerate(ini)]
    return res


BAIXA = 0x4000 if os.name == 'nt' else 0   # BELOW_NORMAL_PRIORITY_CLASS: não disputa com o resto do PC


def roda(cmd):
    r = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, creationflags=BAIXA)
    if r.returncode: sys.exit('falhou: %s\n%s' % (' '.join(cmd[:3]), r.stderr.decode(errors='replace')[-800:]))


def jogo_aberto():
    """o jogo está rodando? (a IA usa a placa inteira: espera o jogador fechar o jogo)"""
    if os.name != 'nt': return False
    r = subprocess.run(['tasklist', '/FI', 'IMAGENAME eq rda_jogo.exe', '/NH'], capture_output=True, creationflags=0x08000000)
    return b'rda_jogo.exe' in r.stdout


def espera_jogo():
    avisou = False
    while jogo_aberto():
        if not avisou: print('ESPERA o jogo está aberto: continuo quando ele fechar', flush=True); avisou = True
        time.sleep(15)


def medidas(video):
    dados = subprocess.check_output([
        'ffprobe', '-v', 'error', '-select_streams', 'v:0', '-count_packets',
        '-show_entries', 'stream=width,height,nb_read_packets', '-of', 'json', video
    ])
    fluxo = json.loads(dados)['streams'][0]
    return fluxo['width'], fluxo['height'], int(fluxo['nb_read_packets'])


def full_hd(ffmpeg, origem, final):
    largura, altura, quadros = medidas(origem)
    if largura != 640 or altura not in (352, 480) or quadros <= 0:
        sys.exit('Formato inesperado em ' + origem)
    destino = (1920 if altura == 352 else 1440, 1080, quadros)
    # Reduz ruído de cor antes da ampliação. Nitidez só na luminância.
    filtros = ['hqdn3d=1.1:1.6:1.8:2.4', 'unsharp=5:5:0.42:5:5:0']
    if altura == 352:
        filtros.extend(['scale=1920:1056:flags=lanczos', 'pad=1920:1080:0:12'])
    else:
        filtros.append('scale=1440:1080:flags=lanczos')
    filtros.append('setsar=1')
    parcial = final + '.parcial.mp4'
    roda([ffmpeg, '-v', 'error', '-y', '-i', origem, '-map', '0:v:0',
          '-vf', ','.join(filtros), '-fps_mode', 'passthrough', '-c:v', 'h264_nvenc',
          '-preset', 'p5', '-rc', 'vbr', '-cq', '15', '-b:v', '0',
          '-pix_fmt', 'yuv420p', '-movflags', '+faststart', parcial])
    if medidas(parcial) != destino:
        sys.exit('Resolução ou número de quadros incorreto em ' + parcial)
    os.replace(parcial, final)
    print(final, destino, flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--iso', required=True)
    modo = ap.add_mutually_exclusive_group(required=True)
    modo.add_argument('--esrgan')
    modo.add_argument('--full-hd', action='store_true', help='1080p com FFmpeg, ffprobe e NVIDIA NVENC')
    ap.add_argument('--saida', default=os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'mods', 'movies'))
    ap.add_argument('--so', type=int, nargs='*'); ap.add_argument('--modelo', default='realesr-animevideov3')
    ap.add_argument('--escala', type=int, default=3); ap.add_argument('--ffmpeg', default='ffmpeg')
    ap.add_argument('--textura', type=float, default=0.6, help='detalhe do original devolvido sobre a IA (0 = desliga)')
    ap.add_argument('--log', help='grava a saída neste arquivo (o launcher lê o PROGRESS dele)')
    a = ap.parse_args()
    exe = os.path.join(a.esrgan or '', 'realesrgan-ncnn-vulkan.exe')
    os.makedirs(a.saida, exist_ok=True)
    if a.log: sys.stdout = sys.stderr = open(a.log, 'a', encoding='utf-8', buffering=1)
    trava = open(os.path.join(a.saida, 'gerando.lock'), 'w')   # um gerador por vez
    try:
        import msvcrt; msvcrt.locking(trava.fileno(), msvcrt.LK_NBLCK, 1)
    except (ImportError, OSError):
        if os.name == 'nt': print('outro gerador já está rodando', flush=True); return
    with open(a.iso, 'rb') as f:
        lista = [x for x in filmes(f) if not a.so or x[0] in a.so]
        print('%d filmes' % len(lista), flush=True)
        total = sum(e - s for s, e in lista); feito = 0
        for n, (s, e) in enumerate(lista, 1):
            final = os.path.join(a.saida, '%d.mp4' % s)
            print('PROGRESS %d %d HD movie %d of %d' % (feito, total, n, len(lista)), flush=True)
            feito += e - s
            if os.path.exists(final): print('[%d/%d] %d já existe' % (n, len(lista), s), flush=True); continue
            espera_jogo()
            tmp = tempfile.mkdtemp(prefix='rda_filme_')
            try:
                f.seek(s * SETOR); d = f.read((e - s) * SETOR)
                k = d.rfind(b'\0\0\1\xb9'); d = d[:k + 4] if k > 0 else d
                pss = os.path.join(tmp, 'f.mpg'); open(pss, 'wb').write(d)
                if a.full_hd:
                    full_hd(a.ffmpeg, pss, final)
                    continue
                ent, sai = os.path.join(tmp, 'in'), os.path.join(tmp, 'out'); os.makedirs(ent); os.makedirs(sai)
                roda([a.ffmpeg, '-v', 'error', '-i', pss, '-map', '0:v:0', '-fps_mode', 'passthrough', os.path.join(ent, '%06d.png')])
                q = len(os.listdir(ent)); print('[%d/%d] setor %d: %d quadros' % (n, len(lista), s, q), flush=True)
                # em lotes de 300 quadros: IA, depois codifica o lote num segmento e apaga os PNG (um filme longo em PNG
                # 1920x1056 passaria de 10 GB). Entre um lote e outro, pausa se o jogador abriu o jogo.
                # Textura: o modelo rápido deixa pele, cabelo e roupa lisos demais ("cera"). Devolve o detalhe fino do quadro
                # original (original ampliado - o mesmo borrado), na força --textura, por cima do resultado da IA. As duas
                # sequências de PNG têm os mesmos números: andam juntas quadro a quadro.
                fc = ('[0:v]format=gbrp[ia];[1:v]scale=w=iw*{e}:h=ih*{e}:flags=lanczos,format=gbrp,split[l1][l2];'
                      '[l2]gblur=sigma=2[bl];[l1][bl]blend=all_expr=clip(128+{k}*(A-B)\\,0\\,255)[det];'
                      '[ia][det]blend=all_expr=clip(A+B-128\\,0\\,255),format=yuv420p[v]').format(e=a.escala, k=a.textura)
                quadros = sorted(os.listdir(ent)); lote, saiq = os.path.join(tmp, 'lote'), os.path.join(tmp, 'saiq'); segs = []
                for i in range(0, len(quadros), 300):
                    espera_jogo()
                    os.makedirs(lote); os.makedirs(saiq)
                    parte = quadros[i:i + 300]
                    for q_ in parte: os.replace(os.path.join(ent, q_), os.path.join(lote, q_))
                    roda([exe, '-i', lote, '-o', saiq, '-n', a.modelo, '-s', str(a.escala), '-f', 'png', '-j', '2:2:2'])
                    if len(os.listdir(saiq)) != len(parte): sys.exit('falhou: a IA gerou %d de %d quadros' % (len(os.listdir(saiq)), len(parte)))
                    seg = os.path.join(tmp, 'seg%04d.mp4' % len(segs)); segs.append(seg)
                    ini = ['-start_number', str(i + 1), '-framerate', '30000/1001']
                    entradas = ini + ['-i', os.path.join(saiq, '%06d.png')] + (ini + ['-i', os.path.join(lote, '%06d.png')] if a.textura > 0 else [])
                    roda([a.ffmpeg, '-v', 'error', '-y'] + entradas + (['-filter_complex', fc, '-map', '[v]'] if a.textura > 0 else []) +
                         ['-frames:v', str(len(parte)), '-c:v', 'libx264', '-preset', 'slow', '-crf', '16', '-pix_fmt', 'yuv420p', seg])
                    shutil.rmtree(lote); shutil.rmtree(saiq)
                lista_seg = os.path.join(tmp, 'segs.txt')
                open(lista_seg, 'w').write(''.join("file '%s'\n" % x.replace('\\', '/') for x in segs))
                parcial = final + '.parcial.mp4'
                roda([a.ffmpeg, '-v', 'error', '-y', '-f', 'concat', '-safe', '0', '-i', lista_seg, '-c', 'copy', '-movflags', '+faststart', parcial])
                os.replace(parcial, final)
            finally:
                shutil.rmtree(tmp, ignore_errors=True)
    print('PROGRESS %d %d HD movies ready' % (total, total), flush=True)
    if not a.so: open(os.path.join(a.saida, 'pronto.txt'), 'w').write('%d\n' % len(lista))
    print('pronto: %s' % os.path.abspath(a.saida), flush=True)


if __name__ == '__main__':
    main()
