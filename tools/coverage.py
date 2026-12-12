#!/usr/bin/env python3
"""Line coverage per source file from gcov data (what `make coverage` prints).

    tools/coverage.py BUILD_DIR            one line per file
    tools/coverage.py BUILD_DIR FILE       the line ranges of FILE that no test reached

Run from the repository root.  Test code (tests/) is left out of the numbers."""
import collections, glob, json, os, subprocess, sys


def collect(build_dir):
    hits = collections.defaultdict(lambda: collections.defaultdict(int))
    for gcda in glob.glob(os.path.join(build_dir, '**', '*.gcda'), recursive=True):
        r = subprocess.run(['gcov', '--json-format', '--stdout', '-o', os.path.dirname(gcda), gcda],
                           capture_output=True, text=True)
        for chunk in r.stdout.splitlines():
            try:
                data = json.loads(chunk)
            except ValueError:
                continue
            for f in data.get('files', []):
                path = os.path.relpath(f['file'])
                if path.startswith('..') or path.startswith('tests/') or not path.endswith(('.cpp', '.h')):
                    continue
                for ln in f['lines']:
                    hits[path][ln['line_number']] += ln['count']
    return hits


def ranges(numbers):
    out, start, prev = [], None, None
    for n in sorted(numbers):
        if start is None:
            start = prev = n
        elif n == prev + 1:
            prev = n
        else:
            out.append((start, prev))
            start = prev = n
    if start is not None:
        out.append((start, prev))
    return ', '.join(str(a) if a == b else '%d-%d' % (a, b) for a, b in out)


def main():
    hits = collect(sys.argv[1])
    if len(sys.argv) > 2:
        lines = hits.get(sys.argv[2], {})
        print('%s not reached: %s' % (sys.argv[2], ranges(l for l, c in lines.items() if c == 0) or 'nothing'))
        return
    total = covered = 0
    for path in sorted(hits):
        if path.endswith('message_template.h'):
            continue                                   # generated id table
        n = len(hits[path])
        c = sum(1 for v in hits[path].values() if v)
        total += n
        covered += c
        print('%-28s %5d lines %5.1f%%' % (path, n, 100.0 * c / n if n else 0))
    print('%-28s %5d lines %5.1f%%' % ('TOTAL', total, 100.0 * covered / total if total else 0))


main()
