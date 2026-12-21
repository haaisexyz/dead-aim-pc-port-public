"""Run on Windows with the launcher's MinGW bin directory on PATH."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import build


def main():
    root = Path(build.ROOT)
    resources = root / "runtime"
    gcc = Path(shutil.which("gcc.exe"))
    windres = Path(shutil.which("windres.exe"))
    # Let the relocated gcc find cc1 without copying the entire toolchain.
    cc1 = subprocess.check_output([gcc, "-print-prog-name=cc1"], text=True).strip()
    env = dict(os.environ, COMPILER_PATH=str(Path(cc1).parent))
    with tempfile.TemporaryDirectory(dir=root, prefix="windres-") as tmp:
        output = Path(tmp) / "res.o"
        cmd = build.resource_command(str(windres), resources, resources / "rda.rc", output)
        subprocess.run(cmd, cwd=root, env=env, check=True)
        expected = output.read_bytes()
        for profile in ("Alexyz(aes)", "Alex yz(aes)"):
            folder = Path(tmp) / profile / "bin"
            folder.mkdir(parents=True)
            compiler = Path(shutil.copy2(gcc, folder))
            tool = shutil.copy2(windres, folder)
            env.update(TEMP=str(folder), TMP=str(folder), TMPDIR=str(folder))
            # Force a path without spaces even if the checkout contains spaces.
            explicit = ["--preprocessor=" + os.path.relpath(compiler, root),
                        "--preprocessor-arg=-E", "--preprocessor-arg=-xc",
                        "--preprocessor-arg=-DRC_INVOKED"]
            for args in ([[], explicit] if " " not in profile else [[]]):
                output.unlink()
                subprocess.run([tool, *args, *cmd[1:]], cwd=root, env=env, check=True)
                if output.read_bytes() != expected:
                    raise AssertionError(f"Resource mismatch for {profile}")
            print(f"PASS {profile}")


if __name__ == "__main__":
    main()
