#!/usr/bin/python3 -I
"""cut.py FILE FROM TO [FROM TO ...]: the lines of FILE from the one that starts with FROM up to, not including, the next that starts with TO.
Lets a test compile a part of a kernel file as it is. A mark that is missing or not the only one is an error, never an empty test."""
import sys

name, *marks = sys.argv[1:]
lines = open(name).read().split('\n')
for start, end in zip(marks[::2], marks[1::2], strict=True):
    first = [i for i, line in enumerate(lines) if line.startswith(start)]
    if len(first) != 1:
        sys.exit(f'{name}: {len(first)} lines start with {start!r}')
    last = next((i for i in range(first[0] + 1, len(lines)) if lines[i].startswith(end)), None)
    if last is None:
        sys.exit(f'{name}: nothing after {start!r} starts with {end!r}')
    print(f'#line {first[0] + 1} "{name}"')
    print('\n'.join(lines[first[0]:last]))
