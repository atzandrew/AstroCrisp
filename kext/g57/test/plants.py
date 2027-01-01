#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Plants faults in a copy of kext/g57 and checks that the tests find each one. A test that has never failed proves little.

    plants.py [-j N] [NAME ...]        NAME: of a list, as `hw` for plants_hw.txt, or a word in a plant's title

Each part has its own list, plants_NAME.txt. A plant:

    == A stop without the chain's flag          the title
    file: g57_hw.hpp                            in kext/g57
    test: hw                                    hw_test.cpp finds it; more than one: `hw sched`. With `threads`: its version for ThreadSanitizer
    says: without the chain's flag              optional: what the test has to say
    <<<<
    (the old text, which is in the file exactly once)
    ====
    (the new text, may be empty)
    >>>>

More than one pair of texts is allowed, and `file:` before each of them if it changes. Lines with # before the first plant are comments.
The test runs as `NAME_test short`: a part of it that takes a few seconds. It has to end with an error, in at most 60 s: no answer also counts as found,
but is said. A plant whose old text is not there exactly once, or that does not compile, is an error of the list."""
import argparse, concurrent.futures, os, pathlib, re, shutil, subprocess, sys, tempfile

HERE = pathlib.Path(__file__).resolve().parent
PART = HERE.parent
OUT = pathlib.Path(os.environ.get('OUT', PART.parent.parent / 'build/g57')).resolve() / 'plants'
FLAGS = '-std=c++20 -O1 -g -Wall -Wextra -Wno-unused'.split()
KIND = {'': ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'], 'threads': ['-DTHREADS', '-fsanitize=thread']}


def read(path):
    plants, lines, i = [], path.read_text().split('\n'), 0
    while i < len(lines):
        line = lines[i]
        i += 1
        if line.startswith('== '):
            plants.append({'title': line[3:].strip(), 'list': path.stem[7:], 'file': None, 'test': [path.stem[7:]], 'says': None, 'texts': []})
        elif not plants:
            if line.strip() and not line.startswith('#'): sys.exit(f'{path.name}:{i}: outside of a plant')
        elif line.startswith('<<<<'):
            old, new, to = [], [], None
            to = old
            while lines[i] != '>>>>':
                if lines[i] == '====' and to is old: to = new
                else: to.append(lines[i])
                i += 1
                if i == len(lines): sys.exit(f'{path.name}: no >>>> in "{plants[-1]["title"]}"')
            i += 1
            plants[-1]['texts'].append((plants[-1]['file'], '\n'.join(old), '\n'.join(new)))
        elif m := re.match(r'(file|test|says): *(.*?) *$', line):
            plants[-1][m[1]] = m[2].split() if m[1] == 'test' else m[2]
        elif line.strip():
            sys.exit(f'{path.name}:{i}: {line}')
    return plants


def run(p, number):
    """(found, text)"""
    with tempfile.TemporaryDirectory(dir=OUT, prefix=f'{p["list"]}-{number}-') as at:
        g57 = pathlib.Path(at, 'kext/g57')
        shutil.copytree(PART, g57)
        for file, old, new in p['texts']:
            if not file or not (g57 / file).is_file(): return False, f'there is no file {file}'
            text = (g57 / file).read_text()
            if text.count(old) != 1: return False, f'the old text is {text.count(old)} times in {file}'
            (g57 / file).write_text(text.replace(old, new))
        kind = 'threads' if 'threads' in p['test'] else ''
        said = ''
        for test in [t for t in p['test'] if t != 'threads']:
            program = pathlib.Path(at, test)
            built = subprocess.run(['clang++', *FLAGS, *KIND[kind], f'test/{test}_test.cpp', '-o', program, '-lpthread'], cwd=g57, capture_output=True, text=True)
            if built.returncode: return False, 'does not compile:\n' + '\n'.join(built.stderr.split('\n')[:6])
            try:
                got = subprocess.run([program, 'short'], cwd=at, capture_output=True, text=True, errors='replace', timeout=60)
            except subprocess.TimeoutExpired:
                return not p['says'], f'{test}: no end'
            said = got.stdout[-3000:] + got.stderr
            if got.returncode == 0: continue
            lines = said.split('\n')
            first = next((l for l in lines if re.search(r'FAIL|ERROR:|WARNING: Thread|runtime error', l)), lines[-1])
            if p['says'] and p['says'] not in said: return False, f'{test} fails, but says: {first.strip()[:200]}'
            return True, f'{test}: {first.strip()[:150]}'
        return False, 'NOT FOUND'


def main():
    a = argparse.ArgumentParser()
    a.add_argument('-j', type=int, default=3)
    a.add_argument('names', nargs='*')
    a = a.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    plants = [p for path in sorted(HERE.glob('plants_*.txt')) for p in read(path)]
    if a.names: plants = [p for p in plants if p['list'] in a.names or any(n in p['title'] for n in a.names if len(n) > 5)]
    bad = 0
    with concurrent.futures.ThreadPoolExecutor(a.j) as pool:
        for p, (found, text) in zip(plants, pool.map(run, plants, range(len(plants)))):
            bad += not found
            print(f'{"ok  " if found else "FAIL"} {p["list"]}: {p["title"]}\n       {text}', flush=True)
    print(f'{len(plants) - bad} of {len(plants)} plants found')
    return 1 if bad or not plants else 0


if __name__ == '__main__':
    sys.exit(main())
