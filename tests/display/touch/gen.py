# The touch headers with the cache instructions of GpiMemory.h replaced by the model's: python3 gen.py PACKAGE OUT
from pathlib import Path as P
import shutil,sys
package,out=map(P,sys.argv[1:3])
shutil.copytree(package/'Touch',out/'Touch')
for name in ('PongMode.h','PongSmmu.h'):shutil.copy(package/name,out)
p=out/'Touch/GpiMemory.h'
s=p.read_text()
at='  // No dirty CPU lines'
assert s.count(at)==1
i=s.index(at)
p.write_text(s[:i]+'  simulateCache(mem,offset,size,invalidate);'+s[s.index('\n}',i):])
