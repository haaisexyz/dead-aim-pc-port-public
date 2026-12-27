#!/usr/bin/env python3
"""Regression harness: runs a scripted scenario of the game, unattended, and reports what changed.

    python tools/regressao.py <scenario> [<scenario> ...] [options]
    python tools/regressao.py --listar

  <scenario>              name of a file in tests/cenarios/ (without .json), or "todos"
  --exe PATH              game executable to test (default bin/rda_jogo.exe)
  --repetir N             run each scenario N times and compare the runs with each other
                          (measures how deterministic the game is)
  --gravar-referencia     save this run as the local reference (.build/regressao/referencia/)
  --sem-referencia        do not compare with the reference
  --env NOME=VALOR        extra environment for the game (repeatable), for A/B tests
  --folha                 also write folha.png: the run's captures side by side, small (to look at)
  --tolerancia PCT        fail a capture when more than PCT %% of its pixels differ
                          (default: the scenario's "tolerancia", or 0.5)

What a run does:
  1. builds an isolated test root in .build/regressao/execucoes/<scenario>-<time>/ with a copy of
     the exe, a neutral config (window, no sound, no HD pack), the saves and the disco\\ collections.
     The user's own config/, saves/ and logs/ are never written.
  2. starts the game in the background (RDA_TESTE_FUNDO) with the scenario's inputs (RDA_TECLAS),
     the frame-time log (RDA_BENCH) and the captures at exact VSyncs (teste_fotos_vsync).
  3. reads logs/rda_jogo.log, logs/frames.csv and the captures, and writes relatorio.json and
     relatorio.txt in the run folder.

Captures and references are images of the game: they stay in .build/ (ignored by Git) and must
never be committed or published.

Exit code: 0 = every scenario ran and matched within tolerance, 1 = a difference or a failure.
Standard library only, so the Python bundled with the launcher can run it.
"""
import argparse
import datetime
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CENARIOS = os.path.join(ROOT, "tests", "cenarios")
BASE = os.path.join(ROOT, ".build", "regressao")
EXECUCOES = os.path.join(BASE, "execucoes")
REFERENCIA = os.path.join(BASE, "referencia")

# Settings forced in every test run, on top of the user's config (which supplies the disc path).
# Window mode, no sound and fixed image options, so a run does not depend on the player's choices.
INI_FIXO = {
    "display": "Janela",
    "tela_cheia": "0",
    "volume": "0",
    "fps": "0",
    "mods": "",
}
PIXEL_LIMIAR = 8   # a pixel "differs" when a channel moves by more than this (0-255)


# ---------------------------------------------------------------- scenarios

def carrega_cenario(nome):
    """A name from tests/cenarios/, or a path to a .json file (exploration scenarios kept elsewhere)."""
    caminho = nome if nome.endswith(".json") else os.path.join(CENARIOS, nome + ".json")
    if nome.endswith(".json"):
        nome = os.path.splitext(os.path.basename(nome))[0]
    with open(caminho, encoding="utf-8") as f:
        c = json.load(f)
    c["nome"] = nome
    for chave in ("descricao", "segundos", "fotos_vsync"):
        if chave not in c:
            raise SystemExit("cenário %s: falta a chave '%s'" % (nome, chave))
    c.setdefault("teclas", [])
    c.setdefault("ini", {})
    c.setdefault("env", {})
    c.setdefault("medir_de_vsync", 0)
    c.setdefault("tolerancia", 0.5)   # % of differing pixels allowed per capture (see docs/DECISOES.md D7)
    return c


def lista_cenarios():
    if not os.path.isdir(CENARIOS):
        return []
    return sorted(f[:-5] for f in os.listdir(CENARIOS) if f.endswith(".json"))


# ---------------------------------------------------------------- test root

def le_ini(caminho):
    linhas = []
    if os.path.exists(caminho):
        with open(caminho, encoding="utf-8", errors="replace") as f:
            linhas = [l.rstrip("\r\n") for l in f]
    return linhas


def escreve_ini(linhas_usuario, extra, caminho):
    """User's config minus the test keys, then the forced values. The game reads the file top to
    bottom and the last value of a key wins, so the forced values go at the end."""
    remover = set(extra) | {"teste_segundos", "teste_fotos_vsync", "teste_teclas", "teste_env"}
    saida = [l for l in linhas_usuario if l.split("=", 1)[0] not in remover]
    saida += ["%s=%s" % (k, v) for k, v in extra.items()]
    with open(caminho, "w", encoding="utf-8", newline="\r\n") as f:
        f.write("\n".join(saida) + "\n")


def monta_raiz(cenario, exe, pasta):
    os.makedirs(os.path.join(pasta, "bin"))
    os.makedirs(os.path.join(pasta, "config"))
    os.makedirs(os.path.join(pasta, "logs"))
    shutil.copy2(exe, os.path.join(pasta, "bin", "rda_jogo.exe"))
    for nome in ("saves", "disco"):
        origem = os.path.join(ROOT, nome)
        if os.path.isdir(origem):
            shutil.copytree(origem, os.path.join(pasta, nome))
    usuario = le_ini(os.path.join(ROOT, "config", "rda.ini"))
    if not any(l.startswith("disc=") for l in usuario):
        raise SystemExit("config/rda.ini não tem disc=: abra o launcher uma vez e escolha a ISO")
    extra = dict(INI_FIXO)
    extra.update({k: str(v) for k, v in cenario["ini"].items()})
    extra["teste_segundos"] = str(cenario["segundos"])
    extra["teste_fotos_vsync"] = ",".join(str(v) for v in cenario["fotos_vsync"])
    escreve_ini(usuario, extra, os.path.join(pasta, "config", "rda.ini"))


# ---------------------------------------------------------------- run

def roda(cenario, exe, pasta, extra_env=()):
    monta_raiz(cenario, exe, pasta)
    env = dict(os.environ)
    for k in list(env):
        if k.startswith("RDA_") or k == "RECVX_HD_TEXTURES":
            del env[k]   # a variable left in the shell would change the run
    env.update({
        "RDA_TESTE_FUNDO": "1",
        "RDA_BENCH": "1",
        "RDA_TECLAS": ",".join(cenario["teclas"]),
    })
    env.update({k: str(v) for k, v in cenario["env"].items()})
    for kv in extra_env:
        k, _, v = kv.partition("=")
        env[k] = v
    limite = cenario["segundos"] + 60
    inicio = time.time()
    try:
        p = subprocess.run([os.path.join(pasta, "bin", "rda_jogo.exe")], cwd=pasta, env=env, timeout=limite)
        codigo = p.returncode
    except subprocess.TimeoutExpired:
        codigo = "tempo esgotado (%d s)" % limite
    return codigo, time.time() - inicio


# ---------------------------------------------------------------- results

def le_bmp(caminho):
    """32-bit BMP written by tira_foto(): 54-byte header, BGRA rows."""
    with open(caminho, "rb") as f:
        dados = f.read()
    if dados[:2] != b"BM":
        raise ValueError("não é BMP: " + caminho)
    inicio = struct.unpack_from("<I", dados, 10)[0]
    larg, alt = struct.unpack_from("<ii", dados, 18)
    bits = struct.unpack_from("<H", dados, 28)[0]
    if bits != 32:
        raise ValueError("BMP de %d bits: %s" % (bits, caminho))
    return larg, abs(alt), dados[inicio:inicio + larg * abs(alt) * 4]


def compara_imagens(a, b):
    """Fraction of differing pixels and mean absolute error (RGB, 0-255). Ignores alpha."""
    la, ha, pa = le_bmp(a)
    lb, hb, pb = le_bmp(b)
    if (la, ha) != (lb, hb):
        return {"tamanho_diferente": [[la, ha], [lb, hb]], "pixels_diferentes_pct": 100.0, "erro_medio": 255.0}
    if pa == pb:
        return {"pixels_diferentes_pct": 0.0, "erro_medio": 0.0}
    diferentes = 0
    soma = 0
    n = la * ha
    # Pure Python over millions of pixels is slow; compare 4-byte words first and only look at the
    # channels of the pixels that changed.
    wa = memoryview(pa).cast("I")
    wb = memoryview(pb).cast("I")
    for i in range(n):
        x, y = wa[i], wb[i]
        if x == y:
            continue
        d0 = abs((x & 255) - (y & 255))
        d1 = abs(((x >> 8) & 255) - ((y >> 8) & 255))
        d2 = abs(((x >> 16) & 255) - ((y >> 16) & 255))
        soma += d0 + d1 + d2
        if max(d0, d1, d2) > PIXEL_LIMIAR:
            diferentes += 1
    return {"pixels_diferentes_pct": round(100.0 * diferentes / n, 4), "erro_medio": round(soma / (3.0 * n), 4)}


def percentil(ordenados, p):
    if not ordenados:
        return 0.0
    k = min(len(ordenados) - 1, max(0, int(round(p / 100.0 * (len(ordenados) - 1)))))
    return ordenados[k]


def tempos_de_quadro(pasta, medir_de_vsync):
    """frames.csv: 'frequency,<qpc hz>' then '<qpc>,<vsync>' per presented frame."""
    caminho = os.path.join(pasta, "logs", "frames.csv")
    if not os.path.exists(caminho):
        return None
    freq = None
    marcas = []
    with open(caminho) as f:
        for linha in f:
            a, _, b = linha.strip().partition(",")
            if a == "frequency":
                freq = float(b)
            elif a and b:
                marcas.append((int(a), int(b)))
    if not freq or len(marcas) < 3:
        return None
    marcas = [m for m in marcas if m[1] >= medir_de_vsync]
    ms = [(marcas[i + 1][0] - marcas[i][0]) * 1000.0 / freq for i in range(len(marcas) - 1)]
    if not ms:
        return None
    ordenados = sorted(ms)
    media = sum(ms) / len(ms)
    pior_1pct = ordenados[-max(1, len(ms) // 100):]
    return {
        "quadros": len(ms),
        "fps_medio": round(1000.0 / media, 2),
        "ms_medio": round(media, 3),
        "ms_p50": round(percentil(ordenados, 50), 3),
        "ms_p99": round(percentil(ordenados, 99), 3),
        "ms_pior": round(ordenados[-1], 3),
        "fps_1pct_low": round(1000.0 / (sum(pior_1pct) / len(pior_1pct)), 2),
        "engasgos": sum(1 for x in ms if x > 2.0 * media),   # frames longer than twice the mean
    }


def le_log(pasta):
    caminho = os.path.join(pasta, "logs", "rda_jogo.log")
    r = {"existe": os.path.exists(caminho), "fim_do_teste": False, "jogo_qps": [], "erros": [],
         "nativo": {}, "nativo_diferencas": []}
    if not r["existe"]:
        return r
    with open(caminho, encoding="utf-8", errors="replace") as f:
        for linha in f:
            if linha.startswith("[nativo] funcao "):
                # [nativo] funcao <end> chamadas N iguais N diferentes N impuras N <nome>  (a última vale)
                p = linha.split()
                try:
                    r["nativo"][p[2]] = {"chamadas": int(p[4]), "iguais": int(p[6]), "diferentes": int(p[8]),
                                         "impuras": int(p[10]), "nome": " ".join(p[11:])}
                except (IndexError, ValueError):
                    pass
            elif linha.startswith("[nativo] DIFERENTE") and len(r["nativo_diferencas"]) < 50:
                r["nativo_diferencas"].append(linha.strip())
            if "[teste] fim" in linha:
                r["fim_do_teste"] = True
            elif "[teste]" in linha and "jogo" in linha:
                try:
                    r["jogo_qps"].append(float(linha.rsplit("jogo", 1)[1].split()[0]))
                except (ValueError, IndexError):
                    pass
            low = linha.lower()
            if ("exce" in low and "[" in low) or "crash" in low or "falhou" in low or "erro fatal" in low:
                if len(r["erros"]) < 20:
                    r["erros"].append(linha.strip())
    return r


def fotos_da_execucao(pasta, cenario):
    saida = {}
    for v in cenario["fotos_vsync"]:
        caminho = os.path.join(pasta, "logs", "v%05d.bmp" % v)
        saida[str(v)] = caminho if os.path.exists(caminho) else None
    return saida


def sha256(caminho):
    h = hashlib.sha256()
    with open(caminho, "rb") as f:
        for bloco in iter(lambda: f.read(1 << 20), b""):
            h.update(bloco)
    return h.hexdigest()


def escreve_png(caminho, larg, alt, rgb):
    import zlib
    linhas = b"".join(b"\x00" + rgb[y * larg * 3:(y + 1) * larg * 3] for y in range(alt))
    def bloco(tipo, dados):
        return struct.pack(">I", len(dados)) + tipo + dados + struct.pack(">I", zlib.crc32(tipo + dados) & 0xFFFFFFFF)
    with open(caminho, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + bloco(b"IHDR", struct.pack(">IIBBBBB", larg, alt, 8, 2, 0, 0, 0))
                + bloco(b"IDAT", zlib.compress(linhas, 6)) + bloco(b"IEND", b""))


def folha(fotos, caminho, larg_celula=480, colunas=3):
    """Contact sheet of the captures (nearest-neighbour shrink), for a quick visual check."""
    validas = [(v, c) for v, c in fotos.items() if c]
    if not validas:
        return None
    celulas = []
    for v, c in validas:
        l, a, px = le_bmp(c)
        alt_cel = max(1, a * larg_celula // l)
        out = bytearray(larg_celula * alt_cel * 3)
        for y in range(alt_cel):
            sy = y * a // alt_cel
            base = sy * l * 4
            for x in range(larg_celula):
                o = base + (x * l // larg_celula) * 4
                d = (y * larg_celula + x) * 3
                out[d] = px[o + 2]; out[d + 1] = px[o + 1]; out[d + 2] = px[o]
        celulas.append((alt_cel, out))
    alt_cel = max(a for a, _ in celulas)
    linhas_n = (len(celulas) + colunas - 1) // colunas
    L, A = larg_celula * colunas, alt_cel * linhas_n
    img = bytearray(L * A * 3)
    for i, (a, px) in enumerate(celulas):
        cx, cy = (i % colunas) * larg_celula, (i // colunas) * alt_cel
        for y in range(a):
            d = ((cy + y) * L + cx) * 3
            img[d:d + larg_celula * 3] = px[y * larg_celula * 3:(y + 1) * larg_celula * 3]
    escreve_png(caminho, L, A, bytes(img))
    return caminho


# ---------------------------------------------------------------- main

def executa_cenario(nome, args, exe):
    cenario = carrega_cenario(nome)
    nome = cenario["nome"]
    carimbo = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    execucoes = []
    for i in range(args.repetir):
        pasta = os.path.join(EXECUCOES, "%s-%s-%d" % (nome, carimbo, i + 1))
        print("[regressao] %s: execução %d de %d em %s" % (nome, i + 1, args.repetir, os.path.relpath(pasta, ROOT)), flush=True)
        codigo, dur = roda(cenario, exe, pasta, args.env)
        log = le_log(pasta)
        fotos = fotos_da_execucao(pasta, cenario)
        execucoes.append({
            "pasta": pasta,
            "codigo_saida": codigo,
            "duracao_s": round(dur, 1),
            "log": log,
            "fotos": fotos,
            "tempos": tempos_de_quadro(pasta, cenario["medir_de_vsync"]),
        })

    rel = {
        "cenario": nome,
        "descricao": cenario["descricao"],
        "exe": exe,
        "exe_sha256": sha256(exe),
        "quando": carimbo,
        "execucoes": execucoes,
        "env_extra": list(args.env),
        "falhas": [],
    }
    for i, e in enumerate(execucoes):
        if e["codigo_saida"] != 0:
            rel["falhas"].append("execução %d: código de saída %s" % (i + 1, e["codigo_saida"]))
        if not e["log"]["fim_do_teste"]:
            rel["falhas"].append("execução %d: o teste não chegou ao fim" % (i + 1))
        for v, c in e["fotos"].items():
            if not c:
                rel["falhas"].append("execução %d: sem captura no VSync %s" % (i + 1, v))
        for d in e["log"]["nativo_diferencas"][:10]:
            rel["falhas"].append("execução %d: %s" % (i + 1, d))

    # determinism: every later run against the first
    if len(execucoes) > 1:
        rel["entre_execucoes"] = {}
        for i in range(1, len(execucoes)):
            difs = {}
            for v, c in execucoes[0]["fotos"].items():
                d = execucoes[i]["fotos"].get(v)
                difs[v] = compara_imagens(c, d) if c and d else None
            rel["entre_execucoes"]["1x%d" % (i + 1)] = difs

    # against the stored reference
    ref = os.path.join(REFERENCIA, nome)
    if not args.sem_referencia and not args.gravar_referencia and os.path.isdir(ref):
        difs = {}
        for v, c in execucoes[0]["fotos"].items():
            r = os.path.join(ref, "v%05d.bmp" % int(v))
            difs[v] = compara_imagens(r, c) if c and os.path.exists(r) else None
            tol = args.tolerancia if args.tolerancia is not None else cenario["tolerancia"]
            if difs[v] and difs[v]["pixels_diferentes_pct"] > tol:
                rel["falhas"].append("VSync %s: %.3f %% dos pixels diferem da referência" % (v, difs[v]["pixels_diferentes_pct"]))
        rel["contra_referencia"] = difs
        try:
            with open(os.path.join(ref, "referencia.json"), encoding="utf-8") as f:
                rel["referencia"] = json.load(f)
        except OSError:
            pass
        # frame time is noisy (other programs, clocks), so a slower run is a warning, not a failure
        tr = (rel.get("referencia") or {}).get("tempos")
        ta = execucoes[0]["tempos"]
        if tr and ta and ta["fps_1pct_low"] < 0.9 * tr["fps_1pct_low"]:
            rel.setdefault("avisos", []).append("1%% low caiu de %.1f para %.1f fps" % (tr["fps_1pct_low"], ta["fps_1pct_low"]))
        if tr and ta and ta["ms_p99"] > 1.1 * tr["ms_p99"] + 0.5:
            rel.setdefault("avisos", []).append("p99 subiu de %.2f para %.2f ms" % (tr["ms_p99"], ta["ms_p99"]))

    if args.gravar_referencia and args.env:
        rel["falhas"].append("--gravar-referencia com --env recusado: a referência é a build sem variáveis extras")
    if args.gravar_referencia and not rel["falhas"]:
        if os.path.isdir(ref):
            shutil.rmtree(ref)
        os.makedirs(ref)
        for v, c in execucoes[0]["fotos"].items():
            shutil.copy2(c, os.path.join(ref, os.path.basename(c)))
        with open(os.path.join(ref, "referencia.json"), "w", encoding="utf-8") as f:
            json.dump({"exe_sha256": rel["exe_sha256"], "quando": carimbo, "tempos": execucoes[0]["tempos"]}, f, indent=2)
        rel["referencia_gravada"] = ref

    for e in execucoes:
        with open(os.path.join(e["pasta"], "relatorio.json"), "w", encoding="utf-8") as f:
            json.dump(rel, f, indent=2, ensure_ascii=False)
    if args.folha:
        for e in execucoes:
            e["folha"] = folha(e["fotos"], os.path.join(e["pasta"], "folha.png"))
    texto = resumo(rel)
    with open(os.path.join(execucoes[0]["pasta"], "relatorio.txt"), "w", encoding="utf-8") as f:
        f.write(texto)
    print(texto, flush=True)
    return not rel["falhas"]


def fmt_dif(d):
    if d is None:
        return "sem imagem"
    if "tamanho_diferente" in d:
        return "tamanho diferente %s" % d["tamanho_diferente"]
    if d["pixels_diferentes_pct"] == 0 and d["erro_medio"] == 0:
        return "idêntica"
    return "%.3f %% pixels, erro médio %.3f" % (d["pixels_diferentes_pct"], d["erro_medio"])


def resumo(rel):
    l = ["== %s: %s" % (rel["cenario"], rel["descricao"]),
         "exe %s%s" % (rel["exe_sha256"][:16], ("  env " + " ".join(rel["env_extra"])) if rel["env_extra"] else "")]
    for i, e in enumerate(rel["execucoes"]):
        t = e["tempos"]
        q = e["log"]["jogo_qps"]
        l.append("execução %d: saída %s em %.0f s, lógica %s quadros/s (mín %s)" % (
            i + 1, e["codigo_saida"], e["duracao_s"],
            "%.1f" % (sum(q) / len(q)) if q else "?", "%.1f" % min(q) if q else "?"))
        if t:
            l.append("  quadros %d | %.1f fps | média %.2f ms | p50 %.2f | p99 %.2f | pior %.2f ms | 1%% low %.1f fps | engasgos %d" % (
                t["quadros"], t["fps_medio"], t["ms_medio"], t["ms_p50"], t["ms_p99"], t["ms_pior"], t["fps_1pct_low"], t["engasgos"]))
        for err in e["log"]["erros"][:5]:
            l.append("  log: " + err)
        nat = e["log"]["nativo"]
        if nat:
            soma = lambda k: sum(x[k] for x in nat.values())
            l.append("  nativo: %d funções chamadas | %d chamadas, %d iguais, %d diferentes, %d impuras" % (
                sum(1 for x in nat.values() if x["chamadas"]), soma("chamadas"), soma("iguais"), soma("diferentes"), soma("impuras")))
            for end, x in sorted(nat.items()):
                l.append("    %s %-36s chamadas %6d iguais %4d dif %d imp %d" % (end, x["nome"][:36], x["chamadas"], x["iguais"], x["diferentes"], x["impuras"]))
    for par, difs in rel.get("entre_execucoes", {}).items():
        l.append("entre execuções %s:" % par)
        for v, d in difs.items():
            l.append("  VSync %s: %s" % (v, fmt_dif(d)))
    if "contra_referencia" in rel:
        l.append("contra a referência (%s):" % rel.get("referencia", {}).get("exe_sha256", "?")[:16])
        for v, d in rel["contra_referencia"].items():
            l.append("  VSync %s: %s" % (v, fmt_dif(d)))
    if rel.get("referencia_gravada"):
        l.append("referência gravada em %s" % os.path.relpath(rel["referencia_gravada"], ROOT))
    for a in rel.get("avisos", []):
        l.append("aviso: " + a)
    l.append("RESULTADO: " + ("ok" if not rel["falhas"] else "FALHOU"))
    for f in rel["falhas"]:
        l.append("  - " + f)
    return "\n".join(l) + "\n"


def main():
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    ap =argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cenarios", nargs="*")
    ap.add_argument("--exe", default=os.path.join(ROOT, "bin", "rda_jogo.exe"))
    ap.add_argument("--repetir", type=int, default=1)
    ap.add_argument("--gravar-referencia", action="store_true")
    ap.add_argument("--sem-referencia", action="store_true")
    ap.add_argument("--tolerancia", type=float, default=None)
    ap.add_argument("--env", action="append", default=[])
    ap.add_argument("--folha", action="store_true")
    ap.add_argument("--listar", action="store_true")
    args = ap.parse_args()
    if args.listar or not args.cenarios:
        for n in lista_cenarios():
            print("%-20s %s" % (n, carrega_cenario(n)["descricao"]))
        return 0
    nomes = lista_cenarios() if args.cenarios == ["todos"] else args.cenarios
    exe = os.path.abspath(args.exe)
    if not os.path.exists(exe):
        raise SystemExit("exe não encontrado: " + exe)
    ok = True
    for n in nomes:
        ok = executa_cenario(n, args, exe) and ok
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
