"""Run the Fong Ling regression in a new game root without changing the user's saves."""
import argparse
from pathlib import Path
import tempfile

from medir_rajadas import measure, check
import regressao


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--poses", action="store_true", help="Sample an extra pose between ticks")
    parser.add_argument("--reference", type=Path, help="Folder of reference BMPs (logs)")
    args = parser.parse_args()
    exe = args.exe.resolve(strict=True)
    scenario = regressao.carrega_cenario("fongling")
    if args.poses:
        scenario["env"].pop("RDA_INTERP")
        scenario["env"].update(RDA_POSE_120="1", RDA_INTERP_TESTE="5960")
    root = Path(regressao.ROOT) / ".build"
    root.mkdir(exist_ok=True)
    run = Path(tempfile.mkdtemp(prefix="fong_", dir=root))
    print(run, flush=True)
    code, seconds = regressao.roda(scenario, str(exe), str(run))
    if code != 0:
        raise SystemExit(f"Game exited with {code} after {seconds:.1f} seconds")
    logs = run / "logs"
    results = list(measure(logs, "Fongling"))
    print(*results, sep="\n")
    errors = []
    try:
        check(logs, "Fongling", results)
    except ValueError as exc:
        errors.append(str(exc))
    if args.reference:
        for tick in scenario["fotos_vsync"]:
            name = f"v{tick:05d}.bmp"
            metric = regressao.compara_imagens(args.reference / name, logs / name)
            print(name, metric)
            if metric["pixels_diferentes_pct"] > scenario["tolerancia"]:
                errors.append(f"Visual mismatch at tick {tick}")
    if args.poses:
        metric = regressao.compara_imagens(logs / "interp_4_t100.bmp", logs / "interp_5_final.bmp")
        print("Replay at t=1", metric)
        if metric["pixels_diferentes_pct"] > scenario["tolerancia"]:
            errors.append("Replay does not match the game at t=1")
    if errors:
        raise SystemExit("\n".join(errors))


if __name__ == "__main__":
    main()
