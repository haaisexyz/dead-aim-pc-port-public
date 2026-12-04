# gera_fsr.py — monta fsr_gl.h: os shaders do AMD FidelityFX FSR 1.0 (EASU + RCAS) para OpenGL 4.3,
# a partir de terceiros/ffx_a.h e terceiros/ffx_fsr1.h (MIT, (c) 2021 Advanced Micro Devices, Inc.;
# terceiros/LICENSE_AMD_FidelityFX_FSR.txt). Port nativo do Dead Aim por haaisexyz.
import os
d = os.path.dirname(os.path.abspath(__file__))
a = open(os.path.join(d, 'terceiros/ffx_a.h')).read()
f = open(os.path.join(d, 'terceiros/ffx_fsr1.h')).read()
topo = '#version 430 core\n#define A_GPU 1\n#define A_GLSL 1\n'
easu = topo + a + '''
layout(std140, binding = 0) uniform Con { uvec4 c0, c1, c2, c3; };
layout(binding = 0) uniform sampler2D tex;
layout(rgba8, binding = 0) uniform writeonly image2D saida;
#define FSR_EASU_F 1
AF4 FsrEasuRF(AF2 p) { return textureGather(tex, p, 0); }
AF4 FsrEasuGF(AF2 p) { return textureGather(tex, p, 1); }
AF4 FsrEasuBF(AF2 p) { return textureGather(tex, p, 2); }
''' + f + '''
layout(local_size_x = 64) in;
void filtra(AU2 pos) { AF3 c; FsrEasuF(c, pos, c0, c1, c2, c3); imageStore(saida, ASU2(pos), AF4(c, 1.0)); }
void main() {
  AU2 g = ARmp8x8(gl_LocalInvocationID.x) + AU2(gl_WorkGroupID.x << 4u, gl_WorkGroupID.y << 4u);
  filtra(g); g.x += 8u; filtra(g); g.y += 8u; filtra(g); g.x -= 8u; filtra(g);
}
'''
rcas = topo + a + '''
layout(std140, binding = 0) uniform Con { uvec4 c0, c1, c2, c3; };
layout(binding = 0) uniform sampler2D tex;
layout(rgba8, binding = 0) uniform writeonly image2D saida;
#define FSR_RCAS_F 1
AF4 FsrRcasLoadF(ASU2 p) { return texelFetch(tex, clamp(p, ASU2(0), textureSize(tex, 0) - 1), 0); }
void FsrRcasInputF(inout AF1 r, inout AF1 g, inout AF1 b) {}
''' + f + '''
layout(local_size_x = 64) in;
void filtra(AU2 pos) { AF3 c; FsrRcasF(c.r, c.g, c.b, pos, c0); imageStore(saida, ASU2(pos), AF4(c, 1.0)); }
void main() {
  AU2 g = ARmp8x8(gl_LocalInvocationID.x) + AU2(gl_WorkGroupID.x << 4u, gl_WorkGroupID.y << 4u);
  filtra(g); g.x += 8u; filtra(g); g.y += 8u; filtra(g); g.x -= 8u; filtra(g);
}
'''
def cstr(nome, s):
    out = ['static const char %s[] =' % nome]
    for l in s.split('\n'):
        out.append('    "' + l.replace('\\', '\\\\').replace('"', '\\"') + '\\n"')
    return '\n'.join(out) + ';\n'
h = '// fsr_gl.h — gerado por gera_fsr.py (não editar). AMD FidelityFX FSR 1.0, MIT, (c) 2021 Advanced Micro Devices, Inc.\n'
h += cstr('FSR_EASU_SHADER', easu) + cstr('FSR_RCAS_SHADER', rcas)
open(os.path.join(d, 'fsr_gl.h'), 'w').write(h)
print('fsr_gl.h:', len(h), 'bytes')
