"""The family's three calls about swaps that do not reach the screen: slot 470 (a question), 471 (clean-up of every swap), 465 (one swap).
   python3 -I swaps.py PACKAGE NativeLegacyDisplay.cpp OUT      the board files, UniXNU's unpatched driver, where swaps.cpp goes

Cuts the driver's own list, clean-up and fence timer out of the finished build copy and puts a small family around them: a queue, the
GPU, one clock. The slots are found by number in the build script's table, whatever they are called there."""
from pathlib import Path
import importlib.util, subprocess, sys, tempfile, types
package, driver, out = map(Path, sys.argv[1:4])
sys.modules['kernel_target'] = types.SimpleNamespace(TRIPLE='', check_object=None)     # from UniXNU's tree
spec = importlib.util.spec_from_file_location('build', package.parent / 'scripts/build-pong-display.py')
build = importlib.util.module_from_spec(spec); spec.loader.exec_module(build)
abi = build.fixture()
header = build.header(abi)      # stops when a name does not hash to its slot's diversity
with tempfile.TemporaryDirectory() as t:
    copy = Path(t) / 'NativeLegacyDisplay.cpp'
    copy.write_bytes(driver.read_bytes())
    for name in ('PongVsync.patch', 'PongScale.patch', 'PongSnap.patch'):
        subprocess.run(['git', 'apply', '--no-index', '--whitespace=error-all', str(package / name)], cwd=t, check=True)
    text = copy.read_text()
for old, new in build.SUBSTITUTIONS:
    assert text.count(old) == 1, old[:60]
    text = text.replace(old, new)


def cut(a, z):
    assert text.count(a) == 1, a
    at = text.index(a)
    return text[at:text.index(z, at)]


names = {slot: name for name, slot in abi['methods'].items()}
family, calls = '', ''
for slot, macro, want in ((465, 'Abort', 'void {}(OriginalLegacySwapRequest *,void *,uint32_t)'),
                          (470, 'Question', 'bool {}() const'), (471, 'ClearUp', 'void {}()')):
    name = names.get(slot, f'opaque{slot}')
    proto = abi['prototypes'].get(name, want.format(name))
    body = {465: '(OriginalLegacySwapRequest *r,void *,uint32_t) {drop(r);}', 470: '{return true;}',
            471: '{while(!queue.empty())drop(queue.front());}'}[slot]
    family += ' virtual ' + (proto.split('(')[0] + body if slot == 465 else proto + ' ' + body) + '\n'
    calls += f'#define {macro} {name}\n'
part = lambda n: f'#undef PART\n#define PART {n}\n#include "swaps.inc"\n'
calls += ''.join(l + '\n' for l in header.splitlines() if l.startswith('#define NATIVE_LEGACY_C'))
(out / 'swaps.cpp').write_text(calls + part(1) + '''struct Family {
 std::deque<OriginalLegacySwapRequest *> queue;
 void drop(OriginalLegacySwapRequest *r) {for(auto i=queue.begin();i!=queue.end();++i)if(*i==r){queue.erase(i);break;}}
 const OriginalLegacySwapRequest *pendingSwapRequest() const {return queue.empty()?nullptr:queue.front();}
 const OriginalLegacySwapRequest *queuedAfter(const OriginalLegacySwapRequest *r) const {
  for(size_t i=0;i+1<queue.size();++i)if(queue[i]==r)return queue[i+1];
  return nullptr;
 }
 virtual ~Family() {}
''' + family + '''};
using IOMobileFramebufferLegacy=Family;
struct Driver : Family {
''' + cut('    const OriginalLegacySwapRequest *validated[8]={};', '    void stat(unsigned index)')
    + cut('    // Microseconds since this request was validated', '    void noteFlipDelay(')
    + cut('    void addValidated(', '    const OriginalLegacySwapRequest *gpuRequest=nullptr;')
    + cut('    struct Taken {', '    const OriginalLegacySwapRequest *firstUntaken()')
    + cut('    const OriginalLegacySwapRequest *fenceFor=nullptr;', '    native_dpu::FetchLayout')
    + part(2)
    + cut('    const OriginalLegacySwapRequest *stagedRequest=nullptr;', '    IOTimerEventSource *fenceTimer=nullptr;')
    + cut('    void fenceTick(bool fromIrq=false) {', '    void flipStagedNow()')
    + cut('#if defined(NATIVE_LEGACY_CANCEL_SWAPS)', '    // macOS: the family calls this slot (notify_swap_done_gated)')
    + '#endif\n};\n' + part(3))
