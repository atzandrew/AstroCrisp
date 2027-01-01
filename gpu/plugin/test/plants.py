#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Mistakes that the tests of this folder's own parts have to find: the stand-in for Metal, kernel_panfrost.c, and ../../metal-test. The other parts have scripts of their own (everything.sh runs all).

    OUT=build/step4/NAME/plants gpu/plugin/test/plants.py [WORD ...]      WORD: part of a title

The list is plants.txt. A plant:

    == the title
    file: gpu/plugin/test/fake/metal.m         from the checkout's root
    test: fake thread                          what finds it. 'NAME [FORM]': NAME_test over the stand-in for our kernel driver; 'panfrost NAME [FORM]': over kernel_panfrost.c;
                                               ('large' over all parts); 'claims': ../../metal-test/claims.py; 'metal TEST ...': tests of metal_test over the plug-in
    <<<<
    (text that is there once)
    ====
    (what takes its place)
    >>>>

The container sees a changed copy in place of the file, so the tree stays as it is. Before the plants each test has to be right without one. Found is: the test ends with an error, or doesn't end in time."""
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
OUT = Path(os.environ.get("OUT", ROOT / "build/plugin-plants")).resolve()
ALL = "device commands resources encoders copies pipelines"
RT = os.path.realpath(subprocess.check_output(["clang", "-print-resource-dir"], text=True).strip() + "/lib")


def read(path: Path) -> list[dict]:
    plants = []
    for part in re.split(r"^== ", path.read_text(), flags=re.M)[1:]:
        m = re.fullmatch(r"(.*)\nfile: (\S+)\ntest: (.*)\n<<<<\n(.*)\n====\n(?:(.*)\n)?>>>>\s*", part, flags=re.S)
        if not m:
            sys.exit("not a plant: " + part.splitlines()[0])
        plants.append(dict(zip(("title", "file", "test", "old", "new"), (x or "" for x in m.groups()))))
    return plants


def box(out: Path, mounts: list[str], env: dict[str, str], *command: str) -> subprocess.CompletedProcess:
    args = ["podman", "run", "--rm", "--init", "--memory", "3g", "--security-opt", "label=disable", "--cap-add=SYS_PTRACE", "-v", f"{ROOT}/build:/w", "-v", "/nix:/nix:ro", "-v", f"{ROOT.parent}/ProjectMalum:/malum:ro",
            "-v", f"{ROOT}/gpu/macos:/mac:ro", "-v", f"{ROOT}:/ac:ro", "-v", f"{ROOT}/gpu/shader-check:/src:ro", "-v", f"{RT}:/usr/lib/clang/22/lib:ro", *mounts, "-w", "/w"]
    for k, v in {"OUT": "/w/" + str(out.relative_to(ROOT / "build")), **env}.items():
        args += ["-e", f"{k}={v}"]
    return subprocess.run([*args, "astrocrisp-gpu", *command], capture_output=True, text=True, errors="replace")


def run(test: str, changed: tuple[str, Path] | None) -> tuple[str, str]:
    """('right', 'wrong' or 'broken', what was said)"""
    word = test.split()
    mounts = ["-v", f"{changed[1]}:/ac/{changed[0]}:ro"] if changed else []
    if word[0] == "claims": # runs here, with a copy of the two folders that it reads
        at = OUT / "claims/gpu"
        shutil.rmtree(at, ignore_errors=True)
        for d in ("metal-test", "plugin"):
            shutil.copytree(ROOT / "gpu" / d, at / d)
        if changed:
            shutil.copy(changed[1], OUT / "claims" / changed[0])
        r = subprocess.run([sys.executable, "-B", at / "metal-test/claims.py"], capture_output=True, text=True)
        return ("wrong" if r.returncode else "right"), r.stdout
    form, panfrost = "plain", word[0] == "panfrost"
    if word[-1] in ("plain", "address", "thread"):
        form = word.pop()
    kind = word[0]
    out = OUT / kind
    if changed: # ninja goes by time
        for f in (out / form / "o").glob(f"*{Path(changed[0]).name}.o"):
            f.unlink()
    script = "/ac/gpu/plugin/test/build.sh"
    if kind == "metal":
        r = box(out, mounts, {"PARTS": ALL, "FORMS": form}, "bash", script, "metal_linux")
        if r.returncode:
            return "broken", r.stdout + r.stderr
        r = box(out, mounts, {}, "timeout", "120", f"/w/{out.relative_to(ROOT / 'build')}/{form}/metal_test", *word[1:])
        said = "\n".join(x for x in r.stdout.splitlines() if "no Metal compiler here" not in x)
        bad = re.search(r"^(OFF|FAIL) ", said, re.M) or not re.search(r"^\d+ passed", said, re.M)
        result = "wrong" if bad else "right"
    else:
        name = word[1] if panfrost else word[0]
        r = box(out, mounts, {"PARTS": "device commands" if panfrost else ALL if name == "large" else "", "FORMS": form, "LIMIT": "60"}, "bash", script, "-r", *(["-p"] if panfrost else []), name + "_")
        said = r.stdout + r.stderr
        result = "right" if r.returncode == 0 else "wrong" if re.search(rf"^(ok  |FAIL) .*{name}_test", said, re.M) else "broken"
    if changed:
        for f in (out / form / "o").glob(f"*{Path(changed[0]).name}.o"):
            f.unlink()
    return result, said


def main() -> int:
    OUT.mkdir(parents=True, exist_ok=True)
    plants = [p for p in read(Path(__file__).with_name("plants.txt")) if not sys.argv[1:] or any(w in p["title"] for w in sys.argv[1:])]
    missed, useless = 0, set()
    for t in dict.fromkeys(p["test"] for p in plants):
        result, said = run(t, None)
        if result != "right":
            bad = [x for x in said.splitlines() if re.search(r"FAIL|OFF |error:", x)] or said.splitlines()[-3:]
            print(f"BROKEN  '{t}' is {result} without any mistake, so its plants say nothing: " + " | ".join(x.strip()[:170] for x in bad[:3]), flush=True)
            useless.add(t)
    for p in plants:
        if p["test"] in useless:
            missed += 1
            continue
        text = (ROOT / p["file"]).read_text()
        if text.count(p["old"]) != 1:
            print(f"GONE    {p['title']}: its text is there {text.count(p['old'])} times")
            missed += 1
            continue
        changed = OUT / "changed" / p["file"]
        changed.parent.mkdir(parents=True, exist_ok=True)
        changed.write_text(text.replace(p["old"], p["new"]))
        result, said = run(p["test"], (p["file"], changed))
        why = next((x for x in said.splitlines() if re.search(r"FAIL|OFF |ERROR|WARNING: Thread|runtime error|no end|error:|YES|only in|no check|never", x)), said.strip().splitlines()[0] if said.strip() else "")
        print(f"{ {'right': 'MISSED ', 'wrong': 'found  ', 'broken': 'BROKEN '}[result]} {p['title']} ({p['test']}): {why.strip()[:170]}", flush=True)
        missed += result != "wrong"
    print(f"{len(plants)} planted, {missed} not found")
    return bool(missed or not plants)


if __name__ == "__main__":
    sys.exit(main())
