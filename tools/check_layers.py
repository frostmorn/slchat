#!/usr/bin/env python3
"""Check that the source layers only depend downwards (what `make check` runs).

    base     no project dependencies
    proto    base
    session  base, proto
    app      base, proto, session

A file includes another as "layer/name.h"; only those includes are checked."""
import glob, os, re, sys

ORDER = ['base', 'proto', 'session', 'app']
bad = 0
for path in sorted(glob.glob('src/*/*.[ch]*')):
    layer = path.split('/')[1]
    if layer not in ORDER:
        print('%s: not in a known layer directory' % path)
        bad += 1
        continue
    for n, line in enumerate(open(path), 1):
        m = re.match(r'\s*#include\s+"(\w+)/[^"]+"', line)
        if m and m.group(1) in ORDER and ORDER.index(m.group(1)) > ORDER.index(layer):
            print('%s:%d: the %s layer must not depend on the %s layer: %s' % (path, n, layer, m.group(1), line.strip()))
            bad += 1
print('layers OK' if not bad else '%d layering violation(s)' % bad)
sys.exit(1 if bad else 0)
