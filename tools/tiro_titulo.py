"""Gera runtime/title.pcm: o tiro de pistola tocado ao confirmar no título.

Som original, sintetizado aqui (nenhum dado do jogo): estalo de ruído, corpo,
pancada grave descendo de tom e uma cauda de reverberação escura, de corredor
de mansão. Saída: PCM mono, 16 bits com sinal, little-endian, 48 kHz, sem
cabeçalho (o formato que recomp/audio.c lê do recurso 101).

    python tools/tiro_titulo.py            -> runtime/title.pcm
    python tools/tiro_titulo.py --wav x.wav  (também grava um WAV para ouvir)
"""
import math
import os
import random
import struct
import sys
import wave

SR = 48000
DUR = 1.15
N = int(SR * DUR)
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def biquad(x, kind, f, q=0.707):
    w = 2 * math.pi * f / SR
    a = math.sin(w) / (2 * q)
    c = math.cos(w)
    if kind == "lp":
        b0, b1, b2 = (1 - c) / 2, 1 - c, (1 - c) / 2
    elif kind == "hp":
        b0, b1, b2 = (1 + c) / 2, -(1 + c), (1 + c) / 2
    else:  # passa-faixa, ganho 1 no centro
        b0, b1, b2 = a, 0.0, -a
    a0, a1, a2 = 1 + a, -2 * c, 1 - a
    b0, b1, b2, a1, a2 = b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0
    y, x1, x2, y1, y2 = [], 0.0, 0.0, 0.0, 0.0
    for v in x:
        o = b0 * v + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2
        x2, x1, y2, y1 = x1, v, y1, o
        y.append(o)
    return y


def env(i, tau, ataque=0.0):
    t = i / SR
    e = math.exp(-t / tau)
    return e * min(1.0, t / ataque) if ataque > 0 else e


def comb(x, atraso, fb, damp):
    buf, k, filt, y = [0.0] * atraso, 0, 0.0, []
    for v in x:
        o = buf[k]
        filt = o * (1 - damp) + filt * damp
        buf[k] = v + filt * fb
        k = (k + 1) % atraso
        y.append(o)
    return y


def allpass(x, atraso, g=0.5):
    buf, k, y = [0.0] * atraso, 0, []
    for v in x:
        b = buf[k]
        o = -v + b
        buf[k] = v + b * g
        k = (k + 1) % atraso
        y.append(o)
    return y


def gera():
    rnd = random.Random(1996)
    ruido = [rnd.uniform(-1, 1) for _ in range(N)]

    # estalo: ruído agudo que morre em poucos milissegundos
    estalo = biquad(ruido, "hp", 1800)
    estalo = [v * env(i, 0.0045, 0.0002) for i, v in enumerate(estalo)]
    # corpo: a explosão na faixa média
    corpo = biquad(biquad(ruido, "bp", 700, 0.8), "lp", 3000)
    corpo = [v * 2.2 * env(i, 0.028, 0.0006) for i, v in enumerate(corpo)]
    # pancada: senoide que desce de 150 Hz a 42 Hz, com um pouco de saturação
    pancada, fase = [], 0.0
    for i in range(N):
        t = i / SR
        f = 42 + 108 * math.exp(-t / 0.035)
        fase += 2 * math.pi * f / SR
        pancada.append(math.tanh(1.8 * math.sin(fase)) * 0.9 * env(i, 0.075, 0.0015))
    # ferrolho: um clique metálico logo depois do disparo
    clique = [0.0] * N
    ini = int(0.055 * SR)
    for i in range(ini, min(N, ini + int(0.012 * SR))):
        j = i - ini
        clique[i] = math.sin(2 * math.pi * 3400 * j / SR) * 0.12 * math.exp(-j / (0.0025 * SR))

    seco = [estalo[i] * 0.9 + corpo[i] + pancada[i] + clique[i] for i in range(N)]

    # eco de corredor: dois rebatimentos discretos, escurecidos
    eco = [0.0] * N
    for atraso, ganho in ((0.083, 0.30), (0.171, 0.18), (0.262, 0.09)):
        d = int(atraso * SR)
        for i in range(d, N):
            eco[i] += seco[i - d] * ganho
    eco = biquad(eco, "lp", 1600)

    # cauda: reverberação de sala grande e fria (Schroeder), bem abafada
    entrada = biquad(seco, "lp", 2500)
    cauda = [0.0] * N
    for atraso in (1557, 1617, 1491, 1422, 1277, 1356):
        for i, v in enumerate(comb(entrada, atraso * 2, 0.86, 0.45)):
            cauda[i] += v / 6
    cauda = allpass(allpass(cauda, 556 * 2), 441 * 2)
    cauda = biquad(biquad(cauda, "hp", 90), "lp", 2200)

    mix = [seco[i] + eco[i] + cauda[i] * 0.55 for i in range(N)]
    mix = [math.tanh(1.3 * v) for v in mix]
    pico = max(abs(v) for v in mix)
    fim = int(0.25 * SR)
    out = []
    for i, v in enumerate(mix):
        g = 0.86 / pico
        if i > N - fim:
            g *= (N - i) / fim
        out.append(max(-32768, min(32767, int(round(v * g * 32767)))))
    return out


def main():
    amostras = gera()
    dados = struct.pack("<%dh" % len(amostras), *amostras)
    with open(os.path.join(ROOT, "runtime", "title.pcm"), "wb") as f:
        f.write(dados)
    if "--wav" in sys.argv:
        w = wave.open(sys.argv[sys.argv.index("--wav") + 1], "wb")
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(SR)
        w.writeframes(dados)
        w.close()
    rms = math.sqrt(sum(v * v for v in amostras) / len(amostras))
    print("title.pcm: %d amostras, %.2f s, pico %d, rms %.0f" % (len(amostras), len(amostras) / SR, max(map(abs, amostras)), rms))


if __name__ == "__main__":
    main()
