#!/usr/bin/env python3
"""Builds the port from the user's own disc image (no bash needed).

  python tools/build.py --iso "<disc.iso>" [--gcc-dir <mingw64\\bin>] [--jobs N]

Steps (everything taken from the game is produced here, inside .build/ and bin/):
  1. copy SLUS_206.69 out of the disc image (SHA-1 checked)        -> .build/SLUS_206.69
  2. generate the function tables from it                          -> .build/config/
  3. translate the game code to C                                  -> .build/gen/
  4. prepare and translate known vector-unit programs from the disc and local captures    -> .build/gen/vu*_nativo.c
  5. compile and link                                              -> bin/rda_jogo.exe

Incremental: objects newer than their sources are kept, so a rebuild after playing (new
vector-unit programs in disco\\) only compiles those and relinks.
Progress is printed as lines "PROGRESS <done> <total> <text>" for the launcher.
"""
import argparse
import concurrent.futures
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from get_elf import SHA1
from prepare_vu import prepare

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RECOMP = os.path.join(ROOT, "recomp")
GSGL = os.path.join(RECOMP, "gsgl")
B = os.path.join(ROOT, ".build")
GEN, OBJ, CFG = os.path.join(B, "gen"), os.path.join(B, "obj"), os.path.join(B, "config")
ELF = os.path.join(B, "SLUS_206.69")
EXE = os.path.join(ROOT, "bin", "rda_jogo.exe")

RUNTIME = ["ee_rt", "iop_hle", "ee_ops", "cdvd_hle", "dma", "gs", "gs_thread", "threads", "ipu", "vu", "vu_core0",
           "vu_core1", "vu1_nat_rt", "audio", "spu", "mods", "mc_hle", "fsr_con", "win_main", "nativo", "guncon_usb"]
NATIVO = os.path.join(ROOT, "src", "nativo")   # the game's code rewritten in readable C++ (phase 2)
RENDERER = ["gs", "gs_mem", "gs_gl", "textures", "aa", "render/gl_loader", "gsgl_ponte", "hdpack", "sdl_compat"]
IMGUI = ["imgui", "imgui_draw", "imgui_tables", "imgui_widgets", "imgui_impl_win32", "imgui_impl_opengl2"]
LIBS = ["-lwinmm", "-lopengl32", "-lgdi32", "-luser32", "-ldwmapi", "-limm32", "-lcomdlg32",
        "-lwindowscodecs", "-lole32", "-luuid", "-ld3d11", "-ld3d12", "-ldxgi"]


def say(*a):
    print(*a, flush=True)


def progress(done, total, text):
    say("PROGRESS %d %d %s" % (done, total, text))


def rel(p):
    """GCC and its linker get paths relative to the project folder: they only handle names in the
    Windows code page, and the project may sit in a folder with other letters."""
    return os.path.relpath(p, ROOT).replace(os.sep, "/")


def manifest_link_args(gxx, spec_file):
    """GCC adds default-manifest.o through a spec function (%:if-exists) whose result it splits at
    spaces: with the compiler under C:/Users/First Last/... the link failed with "ld: cannot find
    C:/Users/First". Then link with the built-in specs minus that function, and pass the manifest
    object as an ordinary input (those keep their spaces)."""
    manifest = run([gxx, "-print-file-name=default-manifest.o"]).strip()
    if " " not in manifest:
        return []
    lines = run([gxx, "-dumpspecs"]).splitlines()
    hook = "%:if-exists(default-manifest.o%s)"
    try:
        endfile = lines[lines.index("*endfile:") + 1]
    except (ValueError, IndexError):
        return []
    if hook not in endfile:
        return []
    with open(spec_file, "w", encoding="utf-8") as f:
        f.write("*endfile:\n" + endfile.replace(hook, "") + "\n\n")
    args = ["-specs=" + rel(spec_file)]
    if os.path.isabs(manifest) and os.path.exists(manifest):
        args.append(manifest)
    return args


def resource_command(windres, resources, src, obj):
    # On Windows, windres defaults to popen. cmd.exe splits the inferred GCC
    # path at '(' when the profile has parentheses but no spaces (issue #23).
    return [windres, "--use-temp-file", "-I", rel(resources), "-i", rel(src),
            "-O", "coff", "-o", rel(obj)]


def run(cmd, log=None):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, cwd=ROOT,
                       creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    out = r.stdout.decode("utf-8", "replace")
    if log:
        with open(log, "w", encoding="utf-8") as f:
            f.write(out)
    if r.returncode != 0:
        say(out[-4000:])
        raise SystemExit("error: command failed: " + " ".join(os.path.basename(c) if i == 0 else c for i, c in enumerate(cmd[:4])) + " ...")
    return out


def newer(target, *sources):
    if not os.path.exists(target):
        return False
    t = os.path.getmtime(target)
    return all(os.path.getmtime(s) <= t for s in sources if os.path.exists(s))


def file_hash(paths):
    h = hashlib.sha1()
    for p in paths:
        with open(p, "rb") as f:
            h.update(f.read())
    return h.hexdigest()


def default_jobs():
    """One compiler per processor, but no more than the free memory holds (the biggest files take ~700 MB
    each): on an 8 GB machine with many cores, Windows started paging and the build seemed to freeze."""
    jobs = max(1, os.cpu_count() or 4)
    try:
        import ctypes

        class MemoryStatus(ctypes.Structure):
            _fields_ = [("dwLength", ctypes.c_ulong), ("dwMemoryLoad", ctypes.c_ulong),
                        ("ullTotalPhys", ctypes.c_ulonglong), ("ullAvailPhys", ctypes.c_ulonglong),
                        ("ullTotalPageFile", ctypes.c_ulonglong), ("ullAvailPageFile", ctypes.c_ulonglong),
                        ("ullTotalVirtual", ctypes.c_ulonglong), ("ullAvailVirtual", ctypes.c_ulonglong),
                        ("ullAvailExtendedVirtual", ctypes.c_ulonglong)]
        m = MemoryStatus(); m.dwLength = ctypes.sizeof(m)
        if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(m)):
            jobs = min(jobs, max(2, int(m.ullAvailPhys >> 20) // 750))
    except Exception:
        pass
    return jobs


def main():
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    ap = argparse.ArgumentParser()
    ap.add_argument("--iso", required=True)
    ap.add_argument("--gcc-dir", default="")
    ap.add_argument("--jobs", type=int, default=0)
    a = ap.parse_args()
    if a.jobs <= 0:
        a.jobs = default_jobs()
    py = sys.executable
    # the translators write C with non-ASCII comments: without UTF-8 mode Python uses the Windows code page
    # (cp1251 on a Russian Windows), which cannot encode them (UnicodeEncodeError in recomp.py)
    os.environ["PYTHONUTF8"] = "1"
    os.environ["PYTHONIOENCODING"] = "utf-8"
    gcc = os.path.join(a.gcc_dir, "gcc.exe") if a.gcc_dir else "gcc"
    gxx = os.path.join(a.gcc_dir, "g++.exe") if a.gcc_dir else "g++"
    windres = os.path.join(a.gcc_dir, "windres.exe") if a.gcc_dir else "windres"
    if a.gcc_dir:
        os.environ["PATH"] = a.gcc_dir + os.pathsep + os.environ.get("PATH", "")
        # GCC's temporary files go next to the tools (the launcher keeps them in a plain-ASCII folder)
        tmp = os.environ.get("RDA_BUILD_TEMP") or os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(a.gcc_dir))), "tmp")
        os.makedirs(tmp, exist_ok=True)
        os.environ["TMP"] = os.environ["TEMP"] = os.environ["TMPDIR"] = tmp
    for d in (GEN, OBJ, CFG, os.path.dirname(EXE), os.path.join(ROOT, "disco", "vu1"), os.path.join(ROOT, "disco", "vu0")):
        os.makedirs(d, exist_ok=True)

    # The updater preserves bin/. Stage the optional release runtime after updates.
    ngx = os.path.join(ROOT, "runtime", "ngx")
    if os.path.isdir(ngx):
        dest = os.path.join(os.path.dirname(EXE), "ngx")
        os.makedirs(dest, exist_ok=True)
        for name in ("LICENSE.txt", "nvngx_dlss.dll", "rda_dlss.dll"):
            src, dst = os.path.join(ngx, name), os.path.join(dest, name)
            if os.path.isfile(src) and (not os.path.isfile(dst) or
                    os.stat(src).st_size != os.stat(dst).st_size or
                    os.stat(src).st_mtime_ns != os.stat(dst).st_mtime_ns):
                try:
                    shutil.copy2(src, dst + ".new")
                    os.replace(dst + ".new", dst)
                except OSError as err:
                    say("Optional DLSS runtime: " + str(err))

    # 1. executable from the disc (only when the disc changes)
    progress(0, 100, "Reading the game executable from your disc")
    stamp = os.path.join(B, "iso.txt")
    disc_stat = os.stat(a.iso)
    iso_id = f"{os.path.abspath(a.iso)}|{disc_stat.st_size}|{disc_stat.st_mtime_ns}"
    if not (os.path.exists(ELF) and os.path.exists(stamp)
            and open(stamp, encoding="utf-8").read() == iso_id and file_hash([ELF]) == SHA1):
        temporary_elf = ELF + ".new"
        run([py, os.path.join(ROOT, "tools", "get_elf.py"), a.iso, temporary_elf])
        os.replace(temporary_elf, ELF)
        with open(stamp, "w", encoding="utf-8") as f:
            f.write(iso_id)

    # 2. function tables
    progress(3, 100, "Mapping the game code")
    fcsv = os.path.join(CFG, "functions.csv")
    if not newer(fcsv, ELF, os.path.join(ROOT, "tools", "analyze_elf.py")):
        run([py, os.path.join(ROOT, "tools", "analyze_elf.py"), ELF, CFG])

    # 3. game code -> C (only when the executable, the tables or the recompiler change)
    progress(6, 100, "Translating the game code to C")
    gen_stamp = os.path.join(GEN, "stamp.txt")
    gen_id = file_hash([ELF, fcsv, os.path.join(RECOMP, "recomp.py"), os.path.join(RECOMP, "hle.txt"), os.path.join(RECOMP, "entradas.txt")])
    if not (os.path.exists(gen_stamp) and open(gen_stamp, encoding="utf-8").read() == gen_id):
        for f in os.listdir(GEN):
            if f.startswith("parte_") or f in ("funcs.h", "tabela.c"):
                os.remove(os.path.join(GEN, f))
        run([py, os.path.join(RECOMP, "recomp.py"), ELF, fcsv, GEN], log=os.path.join(B, "recomp.log"))
        with open(gen_stamp, "w", encoding="utf-8") as f:
            f.write(gen_id)

    # 4. Restore known VU variants from this disc and include additional local captures.
    progress(10, 100, "Reading known vector programs from your disc")
    with tempfile.TemporaryDirectory(prefix="vu-seed-", dir=B) as seeds:
        ready = prepare(a.iso, os.path.join(ROOT, "tools", "vu_disc_catalog.json"),
                        seeds, lambda n, total: progress(10 + (3 * n // total), 100,
                                                        f"Checking vector program {n} of {total}"))
        say(f"Disc VU preparation: {ready[0]} VU0 and {ready[1]} VU1 variants verified")
        # The catalog only reads an image of exactly the catalogued size. The programs are also taken from
        # the game executable itself (SHA-1 checked above, so the same for every dump): native vector code
        # from the first session on any disc image, not only after playing and rebuilding.
        progress(13, 100, "Reading vector programs from the game executable")
        exe_seeds = {u: os.path.join(seeds, f"exe_vu{u}") for u in (0, 1)}
        for unit in (0, 1):
            args = [py, os.path.join(RECOMP, "vu_extrai.py"), ELF, exe_seeds[unit]]
            if unit == 0:
                args.append("--vu0")
            say(run(args).strip())
        progress(14, 100, "Translating vector programs")
        # split into several files that compile in parallel (one 14 MB file took minutes and 2+ GB alone,
        # the last step of the build, where players thought it had frozen)
        novo = os.path.join(seeds, "gerado")
        os.makedirs(novo)
        for unit in (0, 1):
            name = f"vu{unit}"
            args = [py, os.path.join(RECOMP, "vu1_tradutor.py"),
                    os.path.join(ROOT, "disco", name), os.path.join(novo, name + "_nativo.c"),
                    "--seed-dir", seeds, "--seed-dir", exe_seeds[unit], "--partes", "16" if unit else "4"]
            if unit == 0:
                args.append("--vu0")
            say(run(args).strip())
        feitos = set(os.listdir(novo))
        for n in os.listdir(GEN):   # parts of an earlier split that no longer exist
            if n.startswith(("vu0_nativo", "vu1_nativo")) and n.endswith(".c") and n not in feitos:
                os.remove(os.path.join(GEN, n))
        for n in feitos:   # keep the old file (and its object) when nothing changed
            new, old = os.path.join(novo, n), os.path.join(GEN, n)
            if not (os.path.exists(old) and open(new, "rb").read() == open(old, "rb").read()):
                os.replace(new, old)
    if not os.path.exists(os.path.join(RECOMP, "fsr_gl.h")):
        run([py, os.path.join(RECOMP, "gera_fsr.py")])

    # 5. compile
    cc = [gcc, "-fpermissive", "-O2", "-w", "-fno-strict-aliasing", "-I" + rel(RECOMP), "-I" + rel(GEN)]
    glcc = [gcc, "-fpermissive", "-std=gnu11", "-O2", "-w", "-I" + rel(os.path.join(GSGL, "compat")), "-I" + rel(GSGL), "-I" + rel(os.path.join(GSGL, "terceiros"))]
    cxx = [gxx, "-O2", "-w", "-I" + rel(RECOMP), "-I" + rel(os.path.join(RECOMP, "imgui"))]
    hdr_rt = [os.path.join(RECOMP, f) for f in os.listdir(RECOMP) if f.endswith((".h", ".inc"))]
    hdr_gl = [os.path.join(dp, f) for dp, _, fs in os.walk(GSGL) for f in fs if f.endswith(".h")]
    jobs = []   # (source, object, command, extra dependencies)
    for f in sorted(os.listdir(GEN)):
        if f.endswith(".c"):
            src = os.path.join(GEN, f); obj = os.path.join(OBJ, f[:-2] + ".o")
            jobs.append((src, obj, cc + ["-c", rel(src), "-o", rel(obj)], [os.path.join(GEN, "funcs.h"), os.path.join(RECOMP, "ee.h")]))
    for f in RUNTIME:
        src = os.path.join(RECOMP, f + ".c"); obj = os.path.join(OBJ, f + ".o")
        jobs.append((src, obj, cc + ["-DRDA_SEM_MAIN", "-c", rel(src), "-o", rel(obj)], hdr_rt))
    for f in RENDERER:
        src = os.path.join(GSGL, f.replace("/", os.sep) + ".c"); obj = os.path.join(OBJ, "gl_" + os.path.basename(f) + ".o")
        jobs.append((src, obj, glcc + ["-c", rel(src), "-o", rel(obj)], hdr_gl))
    for f in IMGUI:
        src = os.path.join(RECOMP, "imgui", f + ".cpp"); obj = os.path.join(OBJ, "im_" + f + ".o")
        jobs.append((src, obj, cxx + ["-c", rel(src), "-o", rel(obj)], []))
    src = os.path.join(RECOMP, "menu_imgui.cpp"); obj = os.path.join(OBJ, "menu_imgui.o")
    jobs.append((src, obj, cxx + ["-c", rel(src), "-o", rel(obj)],
                 hdr_rt + [os.path.join(RECOMP, "imgui", f) for f in os.listdir(os.path.join(RECOMP, "imgui")) if f.endswith(".h")]))
    resources = os.path.join(ROOT, "runtime")
    src = os.path.join(resources, "rda.rc")
    obj = os.path.join(OBJ, "res.o")
    jobs.append((src, obj, resource_command(windres, resources, src, obj),
                 [os.path.join(resources, name) for name in ("rda.ico", "title.pcm")]))
    for backend in ("dx11_window", "dx12_window"):
        src = os.path.join(RECOMP, backend + ".cpp"); obj = os.path.join(OBJ, backend + ".o")
        headers = [backend + ".h", "dx_output.h"]
        if backend == "dx12_window":
            headers.extend(("dx12_scene.h", "dx12_native_window.h"))
        jobs.append((src, obj, cxx + ["-c", rel(src), "-o", rel(obj)],
                     [os.path.join(RECOMP, header) for header in headers]))

    # Native C++ versions of game functions: each file registers its functions with recomp/nativo.c
    nat_hdr = [os.path.join(NATIVO, f) for f in os.listdir(NATIVO) if f.endswith(".h")] + [os.path.join(RECOMP, "ee.h"), os.path.join(RECOMP, "nativo.h")]
    for f in sorted(os.listdir(NATIVO)):
        if f.endswith(".cpp"):
            src = os.path.join(NATIVO, f); obj = os.path.join(OBJ, "nat_" + f[:-4] + ".o")
            jobs.append((src, obj, [gxx, "-O2", "-std=gnu++17", "-fno-strict-aliasing", "-Wall", "-I" + rel(RECOMP), "-I" + rel(NATIVO),
                                    "-c", rel(src), "-o", rel(obj)], nat_hdr))

    # Compiler identity and the full build recipe invalidate cached objects.
    build_key = hashlib.sha256()
    for tool in (gcc, gxx, windres):
        build_key.update(run([tool, "--version"]).encode("utf-8"))
    build_key.update(file_hash([__file__]).encode("ascii"))
    build_stamp = os.path.join(OBJ, "build-key.txt")
    try:
        with open(build_stamp, encoding="ascii") as stamp_file:
            cached_key = stamp_file.read()
    except FileNotFoundError:
        cached_key = ""
    key = build_key.hexdigest()
    todo = [j for j in jobs if cached_key != key or not newer(j[1], j[0], *j[3])]
    if todo and os.path.exists(build_stamp):
        os.remove(build_stamp)
    total, done = len(todo), 0
    if todo:
        # biggest first, so the long files do not end up alone at the end
        todo.sort(key=lambda j: -os.path.getsize(j[0]))
        with concurrent.futures.ThreadPoolExecutor(a.jobs) as ex:
            futs = {ex.submit(run, j[2]): j for j in todo}
            for fu in concurrent.futures.as_completed(futs):
                fu.result()
                done += 1
                progress(18 + int(77 * done / total), 100, "Compiling (%d of %d)" % (done, total))

    # 6. link
    objs = [j[1] for j in jobs]
    if todo or not newer(EXE, *objs):
        progress(96, 100, "Linking")
        tmp = EXE + ".new"
        run([gxx, "-mwindows", "-static", "-o", rel(tmp)] + manifest_link_args(gxx, os.path.join(OBJ, "link.specs"))
            + [rel(o) for o in objs] + LIBS + ["-Wl,--stack,67108864"])
        os.replace(tmp, EXE)
    with open(build_stamp, "w", encoding="ascii") as stamp_file:
        stamp_file.write(key)
    progress(100, 100, "Ready")
    say("OK: " + EXE)


if __name__ == "__main__":
    main()
