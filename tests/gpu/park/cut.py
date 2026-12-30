"""For park.cpp and bank.cpp: the platform file without its cache maintenance, which only a kernel may do, and the GPU's bank of the SMMU as
PongAdrenoCp.cpp sets it up again. Usage: cut.py PongAdrenoCp.cpp PongAdrenoPlatform.cpp OUTPUT-FOLDER"""
import sys
from pathlib import Path
src, platform, out = Path(sys.argv[1]).read_text(), Path(sys.argv[2]).read_text(), Path(sys.argv[3])


def cut(first, last='\n}\n', src=src):
    assert src.count(first) == 1, (src.count(first), first)
    at = src.index(first)
    return src[at:src.index(last, at) + len(last)]


(out/'bank.inc').write_text(cut('constexpr uint16_t gpu_sids[]', 'sizeof(*gpu_sids);\n') + ''.join(cut(f) for f in (
    'static uint32_t sr(size_t at)\n', 'static bool sw(size_t at, uint32_t v)\n', 'static bool fault_routes(bool ex)\n',
    'static bool flush_bank()\n', 'static bool set_actlr()\n', 'bool PongAdrenoCpTranslate()\n')))
clean = 'static void clean(const void *memory, size_t bytes)\n'
(out/'platform.cpp').write_text(platform.replace(cut(clean, src=platform), clean[:-1] + ' {}\n'))
