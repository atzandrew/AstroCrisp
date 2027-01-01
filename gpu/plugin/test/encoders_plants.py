# SPDX-License-Identifier: MIT
"""The part of encoders_plants.sh in the container. A line of encoders_plants.txt is a plant:

    name | file, from gpu/ | what is there once | what takes its place | test and its arguments

with \\n for a line's end and \\| for a | that could be taken for a border. A test is encoders_..._test of the plug-in, or native_... of gpu/native, which is linked here
from the plug-in's own objects and runs without a GPU. First each test has to be right without a mistake. Found is: it ends with an error, or not in time."""
import os
import shlex
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

GPU, OUT = Path("/ac/gpu"), Path(os.environ["OUT"])
N, W = GPU / "native", OUT / "planted"
NATIVE = [N / "test/jobs.c", N / "test/fake_panfrost.c", N / "test/panfrost.c", GPU / "job-check/job_check.c", GPU / "job-check/hook.c"]


def made_by(target: Path) -> list[str]:
    said = subprocess.run(["ninja", "-C", OUT, "-t", "commands", "-s", str(target)], capture_output=True, text=True, check=True).stdout
    return shlex.split(said.strip().splitlines()[-1])


def object_of(source: Path) -> Path:
    return OUT / "plain/o" / ("gpu_" + str(source.relative_to(GPU)).replace("/", "_") + ".o")


def do(command: list[str]) -> None:
    r = subprocess.run(command, capture_output=True, text=True, cwd=OUT)
    if r.returncode:
        raise RuntimeError("doesn't build: " + next((x for x in r.stderr.splitlines() if "error:" in x or "undefined" in x or "multiple" in x), ""))


def compile_like(like: Path, source: Path, to: Path, folders: list[Path]) -> None:
    """As 'like' was compiled, but 'source', which finds what lies beside it in 'folders'"""
    old, new = made_by(object_of(like)), []
    while old:
        x = old.pop(0)
        if x in ("-c", "-o", "-MF"):
            old.pop(0)
        elif x not in ("-MMD",):
            new.append(x)
    do([new[0], *(f"-I{f}" for f in folders), *new[1:], "-w", "-c", str(source), "-o", str(to)])


def link(test: str, to: Path, changed: tuple[Path, Path] | None) -> None:
    command = made_by(OUT / "plain" / (test if not test.startswith("native_") else "encoders_compute_test"))
    i = command.index("-o")
    command[i + 1] = str(to)
    if test.startswith("native_"): # its own objects; the rest comes out of the archives
        command = [x for x in command if not x.endswith(".o")]
        i = command.index("-o")
        own = [W / "o" / f"{f.stem}.o" for f in (*NATIVE, N / "test" / f"{test}.c")]
        command[i + 2:i + 2] = ["-Wl,--wrap=drmIoctl", *([str(changed[1])] if changed else []), *map(str, own)]
    elif changed:
        place = [k for k, x in enumerate(command) if x.endswith(object_of(changed[0]).name)]
        if place:
            command[place[0]] = str(changed[1])
        else:
            command.insert(i + 2, str(changed[1]))
    do(command)


def run(program: Path, test: str, args: list[str]) -> str | None:
    """None: everything right"""
    environment = {**os.environ}
    if test.startswith("native_"):
        environment |= {"NO_GPU": "1", "JOB_CHECK": "1"}
        args = args if test == "native_recorder" else [str(W / "air"), *args]
    try:
        r = subprocess.run([program, *args], capture_output=True, text=True, errors="replace", timeout=200, cwd=OUT, env=environment)
    except subprocess.TimeoutExpired:
        return "no end"
    if not r.returncode:
        return None
    return next((x.strip() for x in (r.stdout + "\n" + r.stderr).splitlines() if "WRONG" in x or "FAIL" in x or "ERROR" in x), f"exit {r.returncode}")


def plant(number: int, line: list[str]) -> tuple[bool, str]:
    name, file, old, new, test = line
    source, at = GPU / file, W / str(number)
    text = source.read_text()
    if text.count(old) != 1:
        return False, f"GONE    {name}: its text is there {text.count(old)} times"
    at.mkdir(parents=True, exist_ok=True)
    copy = at / source.name
    copy.write_text(text.replace(old, new))
    folders = [at, source.parent]
    test, *args = test.split()
    if source.suffix == ".h": # with a file that includes it
        source = source.with_name("compute.m" if "compute" in test else "render.m")
        copy = at / source.name
        copy.write_text(source.read_text())
    try:
        compile_like(source, copy, at / "changed.o", folders)
        link(test, at / "test", (source, at / "changed.o"))
        why = run(at / "test", test, args)
    except RuntimeError as e:
        return False, f"BROKEN  {name}: {e}"
    finally:
        for f in at.iterdir():
            f.unlink()
        at.rmdir()
    return why is not None, f"found   {name}: {why[:170]}" if why else f"MISSED  {name}"


def main() -> int:
    plants = []
    for line in Path(__file__).with_suffix(".txt").read_text().splitlines():
        if line.strip() and line[0] != "#":
            plants.append([x.strip(" ").replace("\\n", "\n").replace("\\|", "|") for x in line.split(" | ")])
            if len(plants[-1]) != 5:
                sys.exit("not a plant: " + line)
    plants = [p for p in plants if not sys.argv[1:] or any(w in p[0] for w in sys.argv[1:])]
    tests = list(dict.fromkeys(p[4] for p in plants))
    for d in ("o", "air"):
        (W / d).mkdir(parents=True, exist_ok=True)
    natives = sorted({t.split()[0] for t in tests if t.startswith("native_")})
    if natives:
        for f in (*NATIVE, *(N / "test" / f"{t}.c" for t in natives)):
            compile_like(N / "mali_draw.c", f, W / "o" / f"{f.stem}.o", [N / "test", GPU / "job-check", GPU / "shader-test"])
        for f in (*(N / "test/shaders").glob("*.ll"), *(GPU / "device-test/samples").glob("*.ll")):
            do(["llvm-as", str(f), "-o", str(W / "air" / f"{f.stem}.air")])
        for t in natives:
            link(t, W / t, None)
    for t in tests:
        name, *args = t.split()
        why = run(W / name if name in natives else OUT / "plain" / name, name, args)
        if why:
            print(f"'{t}' is wrong without any mistake: {why}")
            return 1
    missed = 0
    with ThreadPoolExecutor(2) as both:
        for found, said in both.map(plant, range(len(plants)), plants):
            missed += not found
            print(said, flush=True)
    print(f"{len(plants)} planted, {missed} not found")
    return int(missed or not plants)


if __name__ == "__main__":
    sys.exit(main())
