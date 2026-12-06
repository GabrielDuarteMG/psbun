"""Differential report of two contract runs: compare.py <ref.json> <psbun.json>.

Prints one line per test id: same | differs: <field> | fails-on-psbun | fails-on-ref.
Exits 1 if any test fails on psbun or differs without an entry in known-differences.json.
SPDX-License-Identifier: GPL-3.0-or-later
"""
from __future__ import annotations

import json
import sys
from pathlib import Path

KNOWN = Path(__file__).with_name('known-differences.json')


def first_difference(a, b, path=''):
    if type(a) is not type(b):
        return path or '<root>'
    if isinstance(a, dict):
        for key in sorted(set(a) | set(b)):
            found = first_difference(a.get(key), b.get(key), f'{path}.{key}' if path else key)
            if found:
                return found
        return None
    if isinstance(a, list):
        if len(a) != len(b):
            return f'{path}[len]'
        for i, (x, y) in enumerate(zip(a, b)):
            found = first_difference(x, y, f'{path}[{i}]')
            if found:
                return found
        return None
    return None if a == b else (path or '<root>')


def compare(ref: dict, psbun: dict, known: dict) -> tuple[list[str], bool]:
    lines = [f'ref {ref.get("bunVersion")} vs {psbun.get("bunVersion")}']
    ok = True
    r, p = ref['results'], psbun['results']
    for test_id in sorted(set(r) | set(p)):
        a, b = r.get(test_id), p.get(test_id)
        if not b or (not b['passed'] and (a and a['passed'])):
            verdict = 'fails-on-psbun'
        elif not a or not a['passed']:
            verdict = 'fails-on-ref' if b['passed'] else 'fails-on-psbun'
        else:
            field = first_difference(a['observed'], b['observed'])
            verdict = f'differs: {field}' if field else 'same'
        note = known.get(test_id)
        if verdict != 'same' and verdict != 'fails-on-ref' and not note:
            ok = False
        if verdict == 'fails-on-ref':
            ok = False
        lines.append(f'{test_id}: {verdict}' + (f'  (known: {note})' if note and verdict != 'same' else ''))
    return lines, ok


def main(argv) -> int:
    if len(argv) != 3:
        print(__doc__.splitlines()[0], file=sys.stderr)
        return 2
    ref, psbun = (json.loads(Path(p).read_text()) for p in argv[1:])
    known = json.loads(KNOWN.read_text()) if KNOWN.exists() else {}
    lines, ok = compare(ref, psbun, known)
    print('\n'.join(lines))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv))
