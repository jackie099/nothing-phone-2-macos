"""python3 -I irq.py PACKAGE OUT: the interrupt loop of the ArmCpu that is built (ref/ArmCpu.cpp, UniXNU's 3c8744f, with our patch) for irq.cpp."""
from pathlib import Path
import hashlib, re, subprocess, sys
package, out = map(Path, sys.argv[1:3])
driver = Path(__file__).parent / 'ref/ArmCpu.cpp'
pin = re.search(r"hexdigest\(\) != '([0-9a-f]{64})'", (package.parent / 'scripts/build-pong-smp.py').read_text())[1]
assert hashlib.sha256(driver.read_bytes()).hexdigest() == pin, 'ref/ArmCpu.cpp is not the driver that is built'
(out / 'ArmCpu.cpp').write_bytes(driver.read_bytes())
(out / 'ArmCpuSleep.h').write_bytes((driver.parent / 'ArmCpuSleep.h').read_bytes())   # the patch changes it too
subprocess.run(['patch', '--batch', '--fuzz=0', '-s', '-p1', '-i', package / 'Smp/ArmCpu.patch'], cwd=out, check=True)
text, smp = (out / 'ArmCpu.cpp').read_text(), (package / 'Smp/PongSmp.h').read_text()


def cut(source, start):
    """From `start` to the brace in the first column that ends it."""
    assert source.count(start) == 1, start
    at = source.index(start)
    return source[at:source.index('\n}', at) + 2] + '\n'


loop = cut(text, 'void ArmCpu::interrupt (void)')
for asm, call in (('__asm__ volatile ("mrs %0, icc_iar1_el1" : "=r" (id));', 'id = gic.take ();'),
                  ('__asm__ volatile ("msr icc_eoir1_el1, %0\\n\\tisb" :: "r" (id) : "memory");', 'gic.end (id);')):
    assert loop.count(asm) == 1, asm
    loop = loop.replace(asm, call)


def part(source, start, end):
    """A piece inside a function, or nothing where it is not there."""
    at = source.find(start)
    return '' if at < 0 else source[at:source.index(end, at)]


(out / 'irq.inc').write_text(
    ('' if 'armcpu_spi_storm_count = 0;' in text else 'static uint64_t armcpu_spi_storm_count;static uint32_t armcpu_spi_storm_id;\n') +
    part(text, 'volatile uint64_t armcpu_spi_storm_count = 0;', '}') + cut(text, 'static bool spiDispatch (uint32_t intid)') + loop +
    '// The end of the first row of kern.pong_core_off_stats, and of the report line every ten seconds.\nstatic void row0(char *row, unsigned size) {\n' +
    '(void)row;(void)size;\n' + part(text, '    const uint64_t storms = ', '    return static_cast<unsigned> (strnlen (row, size));') +
    '}\nstatic void report(char *line, size_t size) {\nint used = 0;\n' +
    part(smp.replace('sizeof(line)', 'size'), 'used += snprintf(line + used, size - used, " ipiSent=', '        }') + '(void)used;\n}\n')
