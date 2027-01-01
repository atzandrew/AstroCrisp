#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Which test covers which claim: claims.py [-l]. Compares claims.def, which is written by hand, with the driver's table (../plugin/g57_flags.def, g57_claims.c) and the names in the tests' CLAIMs.
Wrong are: a question in only one of both lists, a YES without a check, a family's need without a check, and a check of something that nobody asks. -l: the whole list."""
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
TESTS = ["metal_test", "order", "memory", "drawing", "features"]


def plain(path: Path) -> str:
    return re.sub(r"/\*.*?\*/", "", path.read_text(), flags=re.S)


def first_argument(text: str) -> str:
    depth = 0
    for m in re.finditer(r'"[^"]*"|[()\[\]{},]', text):
        if m[0] == "," and not depth:
            return text[:m.start()]
        depth += m[0] in tuple("([{")
        depth -= m[0] in tuple(")]}")
    return text


def main() -> int:
    table = {n: k for k, n in re.findall(r"\b(FACT|YES|LATER|NO)\((\w+)", plain(HERE / "../plugin/g57_flags.def"))}
    needs = {n.replace(" ", "_"): k for n, k in re.findall(r'\{"([^"]+)", "[^"]*", G57_(\w+), [CAB |]+\}', plain(HERE / "../plugin/g57_claims.c"))}
    ours = {n: k for k, n in re.findall(r"\b(ALWAYS|SHOWN|NEVER)\((\w+)\)", plain(HERE / "claims.def"))}
    our_needs = set(re.findall(r'\bNEED\("([^"]+)"', plain(HERE / "claims.def")))
    checks: dict[str, set[str]] = {}
    for t in TESTS:
        text, run = plain(HERE / f"{t}.m"), ""
        names = dict(re.findall(r'#define (\w+) "([^"]+)"', text)) | {n: " ".join(re.findall(r'"([^"]*)"', v)) for n, v in re.findall(r"char \*const (\w+)\[\] = \{([^}]*)\}", text)}
        for line in text.splitlines():
            if m := re.match(r"static [^=;(]*?(\w+)\(.*\{", line):
                run = m[1]
            for call in re.finditer(r"CLAIM\(", line):
                head = first_argument(line[call.end():])
                strings = re.findall(r'"([^"]*)"', head) + [v for k, v in names.items() if re.search(rf"\b{k}\b", head)]
                for name in " ".join(strings).split():
                    checks.setdefault(name, set()).add(f"{t}.m {run}")
    wrong = [f"only in the driver's table: {n}" for n in sorted(table.keys() - ours.keys())] + [f"only in claims.def: {n}" for n in sorted(ours.keys() - table.keys())]
    wrong += [f"only in the driver's needs: {n}" for n in sorted(needs.keys() - our_needs)] + [f"a need only in claims.def: {n}" for n in sorted(our_needs - needs.keys())]
    wrong += [f"{n}: the driver has {k}, claims.def {ours[n]}" for n, k in table.items() if n in ours and (k == "FACT") != (ours[n] == "ALWAYS")]
    wrong += [f"YES in the driver, NEVER in claims.def: {n}" for n, k in table.items() if k == "YES" and ours.get(n) == "NEVER"]
    wrong += [f"no check: {n}" for n in sorted(({n for n, k in ours.items() if k == "SHOWN"} | {n for n in our_needs if needs.get(n) != "NO"}) - checks.keys())]
    wrong += [f"a check of what nobody asks: {n} ({', '.join(sorted(checks[n]))})" for n in sorted(checks.keys() - ours.keys() - our_needs) if re.match("supports|is[A-Z]|are", n)]
    if "-l" in sys.argv:
        for n in sorted(checks):
            print(f"{n:70} {ours.get(n, 'NEED' if n in our_needs else '-'):7} {', '.join(sorted(checks[n]))}")
    print("\n".join(wrong + [f"{len(ours)} questions and {len(our_needs)} needs, {len(checks)} names with a check, {len(wrong)} wrong"]))
    return bool(wrong)


sys.exit(main())
