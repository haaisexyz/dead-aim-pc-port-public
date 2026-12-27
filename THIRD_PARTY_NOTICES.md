# Third-party notices

## Code included in this repository

| Component | Where | License | Copyright / notice |
|---|---|---|---|
| [recvx-enhanced-port](https://github.com/aikatore/recvx-enhanced-port) (GPU renderer for the PS2 Graphics Synthesizer, adapted) | `recomp/gsgl/` | MIT | © 2026 aikatore and contributors — `recomp/gsgl/LICENSE_recvx-enhanced-port.txt` |
| SMAA 1x shaders (inside the renderer) | `recomp/gsgl/aa.c`, `recomp/gsgl/smaa_tables.h` | MIT | © 2013 Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro, Diego Gutierrez — notice in `aa.c` |
| xxHash 0.8.3 | `recomp/gsgl/terceiros/xxhash.h` | BSD-2-Clause | © Yann Collet — `recomp/gsgl/terceiros/LICENSE_xxHash.txt` |
| bcdec | `recomp/gsgl/terceiros/bcdec.h` | MIT or Unlicense | Sergii "iOrange" Kudlai — text at the end of the file |
| stb_image | `recomp/gsgl/terceiros/stb_image.h` | MIT or public domain | Sean Barrett — text at the end of the file |
| Dear ImGui 1.9x (settings menu) | `recomp/imgui/` | MIT | © Omar Cornut — `recomp/imgui/LICENSE.txt` |
| AMD FidelityFX Super Resolution 1.0 | `recomp/terceiros/ffx_a.h`, `ffx_fsr1.h` (converted at build time by `recomp/gera_fsr.py`) | MIT | © Advanced Micro Devices, Inc. — `recomp/terceiros/LICENSE_AMD_FidelityFX_FSR.txt` |
| NVIDIA Image Scaling (NIS) shader | `recomp/nis_gl.h` | MIT | © 2022 NVIDIA Corporation & affiliates — `recomp/LICENCA_NVIDIA_NIS.txt` and the header of `nis_gl.h` |
| MPEG-2 variable-length code tables | `recomp/ipu_tab.h` | — | Written from ISO/IEC 13818-2, Annex B (tables of codes, not copied code) |

## Build tools (not included)

On the first start the launcher downloads these from their official sources, checks each file
against a fixed SHA-256 and keeps them in `%LOCALAPPDATA%\DeadAimPort\tools`. They are not part
of this repository or of the releases.

| Tool | Version | Source | License |
|---|---|---|---|
| Python (embeddable package) | 3.12.10 | python.org | PSF License |
| rabbitizer (MIPS / R5900 disassembler) | 1.16.2 | PyPI | MIT |
| pyelftools | 0.33 | PyPI | Unlicense (public domain) |
| MinGW-w64 / GCC (WinLibs build, UCRT, POSIX threads) | GCC 16.2.0, mingw-w64 14.0.0 r3 | github.com/brechtsanders/winlibs_mingw | GCC: GPL-3.0 with the GCC Runtime Library Exception (programs built with it are not affected); mingw-w64 runtime: ZPL / MIT-style |

The launcher is compiled with the C# compiler of the .NET Framework 4, part of Windows.

## Other credits

- [PCSX2 community patch collection](https://github.com/PCSX2/pcsx2_patches) distributes the
  original No-Interlacing patch. The port supports applying a user's local copy, as described
  in the README. Widescreen uses the port's own 16:9 projection.
- Fonts are not distributed: the launcher and the menu use fonts already installed on Windows.

## NVIDIA DLSS

This software contains source code provided by NVIDIA Corporation. The optional NVIDIA runtime and SDK components in the release are covered by [NVIDIA's license](runtime/ngx/LICENSE.txt) and excluded from the project's MIT license. Source builds can install the optional module with tools/build_ngx.cmd.
