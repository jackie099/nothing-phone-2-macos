"""Does desk45d's check-pmos.py notice damage? One instruction of a copy of the linked kernel each time. On the build host:
cd ~/pong-uefi-work/unibase2-home/pong-uefi-work && nice -n 10 python3 -IB desk45d-make/damage.py
After a chain that failed at stage pmos: the same from inside desk45d.failed there."""
import subprocess, sys, struct, os, pathlib
M=pathlib.Path(__file__).resolve().parent; code=pathlib.Path('track-desk45d/scripts/check-pmos.py').read_text()
g={}
import io, contextlib
with contextlib.redirect_stdout(io.StringIO()): exec(code,g)
raw=g['raw']; image=g['images']
def offset(va):
    probe=[]
    for im in g['images']+[g['top']]:
        try: b=im.read(va-64,128)
        except Exception: continue
        at=raw.find(b)
        while at>=0:
            probe.append(at+64); at=raw.find(b,at+1)
        return probe
nop=0xd503201f
w1,w2,drain=g['w1'],g['w2'],g['drain']
# The marker's address: in _pong_data_extent itself, or in optedIn() if that is called.
inside=(g['asks'],min(a for a in g['symbols'] if a>g['asks'])-4) if g['asked'] else (g['args']+4,g['idle']-4)
mark=[va for va in range(*inside,4) if g['marker'] in [g['text'](x,16) for x in g['points_at'](va,va+4)]]
cases={'first validator removed':(w1,nop),'second validator removed':(w2,nop),'barrier before bell removed':(w2+8,nop),'barrier after bell removed':(w2+24,nop),
 'bell at another register':(w2+12,g['word'](w2+12)+(4<<10)),'drain removed':(drain,nop),'boot arguments not asked':(g['args'],nop),
 'other marker text':(mark[0]+4,g['word'](mark[0]+4)+(1<<10)),'host not asked if idle':(g['idle'],nop),'one denial removed':(g['calls_to']('validateWrites','denyPacket')[3],nop)}
if g['asked']: cases.update({'opt-in not asked':(g['asked'][0],nop),'its answer ignored':(g['leave'],nop)})
def votes(start): return [start+4*i for i,w in enumerate(g['code'][start]) if g['direct'](start+4*i,w)==g['vote']]
def call(va,to): return 0x94000000|((to-va)//4&0x3ffffff)
(request,),window=g['requests'],min(g['windows'])
ask,look=votes(request)[0],votes(window)[0]
batch=next(va for va,_ in g['calls'](g['find']('writeBatch')) if va not in (w1,w2,drain)) # some other call in there
cases.update({'Data request without a vote':(ask,nop),'way around the vote':(ask-4,0x14000002),'root window without a vote':(look,nop),
 'vote inside the write batch':(batch,call(batch,g['vote'])),
 'jump to a transfer instead of the vote':(ask,0x14000000|((g['find']('_pong_data_extent')-ask)//4&0x3ffffff))})
# Where the walk trusts a constant: the jump gone, and another value in the register right before it, unknown and then 0.
trusted=sorted(d for d in g['decided'] if window<=d[0]<window+4*len(g['code'][window])) # none if the compiler places the call so that no jump needs it
for n,(va,reg,value) in enumerate(trusted):
    cases.update({f'refused window goes on, jump {n}':(va,nop),f'its result unknown, jump {n}':(va-4,0x2a0003e0|reg),f'its result 0, jump {n}':(va-4,0x52800000|reg)})
# The vote's end: gone in a Data request, in a root window; one too many in the write batch.
def ends(start): return [start+4*i for i,w in enumerate(g['code'][start]) if g['direct'](start+4*i,w)==g['find']('_pong_memvote_ufs_done')]
assert ends(request) and ends(window)
for n,va in enumerate(ends(request)): cases[f'Data request that keeps the memory fast, way out {n}']=(va,nop)
for n,va in enumerate(ends(window)): cases[f'root window that keeps the memory fast, way out {n}']=(va,nop)
cases['end of the vote inside the write batch']=(batch,call(batch,g['done']))
# The queries about WriteBooster.
q1,q2,qdrain,gate,no=(g[n] for n in ('q1','q2','qdrain','gate','no'))
other=[va for va,to in g['calls'](g['exact']('_sysctl_pong_ufs_depth')) if to==g['exact']('_pong_ufs_depth')][0]
cases.update({'query: first validator removed':(q1,nop),'query: second validator removed':(q2,nop),'query: barrier before bell removed':(q2+8,nop),
 'query: barrier after bell removed':(q2+24,nop),'query: bell at another register':(q2+12,g['word'](q2+12)+(4<<10)),'query: drain removed':(qdrain,nop),
 'query: gate not asked':(gate,nop),"query: gate's no ignored":(gate+4,nop),"query: gate's no and yes exchanged":(gate+4,no^(1<<24)),
 "query: gate's no goes on":(gate+4,no&~(0x7ffff<<5)|1<<5 if no>>24==0x34 else no&~(0x3fff<<5)|1<<5),
 'query: one denial removed':(g['calls_to']('validateQuery','denyPacket')[1],nop),
 'query: sent by a Data write':(g['calls_to']('_pong_data_sector','hostIdle')[0],call(g['calls_to']('_pong_data_sector','hostIdle')[0],g['find']('sendQuery'))),
 'query: switched by another sysctl':(other,call(other,g['exact']('_pong_ufs_wb_set')))})
real=pathlib.Path('out-desk45d/pong/macos-27.3-26C5035r/pong_macos/kernel/kernel.macho')
bad=0
for name,(va,new) in cases.items():
    at=offset(va); assert len(at)==1,(name,at)
    b=bytearray(raw); b[at[0]:at[0]+4]=struct.pack('<I',new)
    (M/'k.macho').write_bytes(b)
    r=subprocess.run([sys.executable,'-IB','-c',code.replace("f=Path('"+str(real)+"')",f"f=Path({str(M/'k.macho')!r})")],capture_output=True,text=True)
    hit=(r.stderr.strip().splitlines() or ['PASSED'])[-1]; bad+=r.returncode==0
    line=[l.strip() for l in r.stderr.splitlines() if 'line' in l][-1:] 
    print('noticed' if r.returncode else 'MISSED ',name,hit[:40],line)
(M/'k.macho').unlink(); print('missed',bad)
