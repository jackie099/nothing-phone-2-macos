"""python3 -I sleep.py PACKAGE OUT: PongSleep.cpp for sleep.cpp: its registers are the test's, and its one call of the hypervisor is counted."""
from pathlib import Path
import re, sys
package, out = map(Path, sys.argv[1:3])
text = (package / 'Sleep/PongSleep.cpp').read_text()


def once(old, new):
    global text
    assert text.count(old) == 1, old
    text = text.replace(old, new)


text = re.sub(r'^#include <.*\n', '', text, flags=re.M)
at = text.index('    bool open(uint64_t pa, uint64_t bytes) {')
text = text[:at] + '    bool open(uint64_t pa, uint64_t bytes) {va = pa; return bytes != 0;}\n' + text[text.index('    uint32_t r(uint32_t offset)', at):]
once('    volatile uint32_t *va;\n', '    uint64_t va;\n')
once('return va[offset / 4];', 'return sim_read(va, offset);')
once('va[offset / 4] = value;', 'sim_write(va, offset, value);')
once('__asm__ volatile("dsb sy" ::: "memory");', '')
at = text.index('void feed() {')
text = text[:at] + 'void feed() {++fed;}' + text[text.index('\n}\n', at) + 2:]
assert '__asm__' not in text
(out / 'PongSleep.inc').write_text(text)
