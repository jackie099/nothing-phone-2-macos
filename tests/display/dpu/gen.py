from pathlib import Path as P
import re,sys
s=(P(sys.argv[1])/'PongDpu.h').read_text()
s=s.replace('#include <IOKit/IOBufferMemoryDescriptor.h>','')
assert s.count('#include "PongLtpo.h"')==1
s=s.replace('#include "PongLtpo.h"',(P(sys.argv[1])/'PongLtpo.h').read_text().replace('#pragma once\n','').replace('#include <kern/sched_prim.h>\n',''))
s,seen=re.subn(r'__asm__ volatile\([^;]*cntvct_el0[^;]*\);','now=mockCounter();',s)
assert seen==2
s,count=re.subn(r'__asm__ volatile\([^;]*\);','(void)0;',s)
assert count>=5
P('host.inc').write_text(s)
