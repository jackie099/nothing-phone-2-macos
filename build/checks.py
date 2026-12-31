"""What desk45d's own scripts say differently from base45d's. Texts in, texts out; every replacement must fit exactly once."""


def swap(text, *pairs):
    for old, new in pairs:
        assert text.count(old) == 1, (text.count(old), old[:90])
        text = text.replace(old, new)
    return text


def pmos(text):
    """check-pmos.py: everything it proves about the read batch, now also about the write batch, and the memory vote before each request.
    Nothing is taken away. Between the second validator and the load of the controller's address the compiler may form the address of the page
    that holds it (ADRP into the same register), which touches nothing."""
    text = swap(text, ('    load,dsb,add,mov,store,dsb2=[word(v+4*k) for k in range(1,7)]\n',
                       '    if word(v+4)&0x9f000000==0x90000000:\n'
                       '        assert word(v+8)>>5&31==word(v+4)&31\n'
                       '        v+=4\n'
                       '    load,dsb,add,mov,store,dsb2=[word(v+4*k) for k in range(1,7)]\n'))
    return text.rstrip('\n') + '''
# The write batch (kern.pong_ufs_write): the same proof as for the read batch, on its own functions.
w1,w2=calls_to('writeBatch','validateWrites')
drain,=calls_to('writeBatch','drainReads')
assert w1<w2<drain and calls_to('validateWrites','batchWriteOK')
assert len(calls_to('validateWrites','denyPacket'))==6
doorbell(w2)
# Like _pong_data_sector it asks the boot arguments for the owner's opt-in first. The compiler puts optedIn() itself in here, so look for what it
# compares with: between the call that gets the arguments and the next one, the code must point at the exact marker, as _pong_data_sector's callee does.
def points_at(start,stop):
    for va in range(start,stop,4):
        page,add=word(va),word(va+4)
        if page&0x9f000000==0x90000000 and add&0xffc00000==0x91000000 and page&31==add>>5&31:
            pages=((page>>5&0x7ffff)<<2|page>>29&3)
            yield (va&~0xfff)+((pages^0x100000)-0x100000)*0x1000+(add>>10&0xfff)
def text(va,n):
    for im in images+[top]:
        try:return im.read(va,n)
        except Exception:pass
marker=b'pong-data-ufs=1'+bytes(1)
asks=find('optedInEPKc')
assert marker in [text(x,len(marker)) for x in points_at(asks,min(a for a in symbols if a>asks)-4)]
args,=calls_to('_pong_data_extent','_PE_boot_args')
idle,=calls_to('_pong_data_extent','hostIdle')
batch,=calls_to('_pong_data_extent','writeBatch')
asked=calls_to('_pong_data_extent','optedInEPKc')
if asked: # or it is called: at once with those arguments, and a 0 leaves past the write. In between it may only load something from its stack.
    leave=args+8
    while word(leave)&0xffc003e0==0xf94003e0 and word(leave)&31: leave+=4
    assert asked==[args+4] and leave<idle and word(leave)&0xff00001f==0x34000000 and leave+4*(word(leave)>>5&0x7ffff)>batch and not word(leave)>>23&1
else:
    assert marker in [text(x,len(marker)) for x in points_at(args+4,idle-4)]
assert args<idle<batch
assert not calls_to('_pong_data_sector','writeBatch') and not calls_to('_pong_data_read','writeBatch')
for key in (b'pong_ufs_write',b'write extent',b'write packet',b'write UTRD',b'write PRDT',b'write parts',b'write doorbell',b'PONG_UFS write failed'):
    assert key in raw,key
print('PASS linked batch write, batchWriteOK, six denials, two validators, ordered doorbell, drain, opt-in and idle host before the data is copied')
# The memory vote (pong_memvote_disk): once per Data request and once per root window, outside of the batches, so what is proven above about the doorbells
# holds as it is. This walks the linked code: from the entry of each function that starts such a transfer, no path may get to it before the vote's call.
import bisect
order=sorted(symbols)
def body(start):
    size=(order[bisect.bisect_right(order,start)]-start)//4
    for im in images+[top]:
        try:return struct.unpack(f'<{size}I',im.read(start,4*size))
        except Exception:pass
    return ()
code={start:body(start) for start in order[:-1]}
def relative(ins,at,bits):
    value=ins>>at&(1<<bits)-1
    return (value^1<<bits-1)-(1<<bits-1)
def direct(va,ins): # target of a direct call or jump
    return va+4*relative(ins,0,26) if ins>>26 in (0b100101,0b000101) else None
def users(part): # all functions that call it or jump to it
    to=find(part)
    return {start for start,words in code.items() if start!=to and any(direct(start+4*i,ins)==to for i,ins in enumerate(words))}
# The walk keeps the constants in x19-x28 (a call preserves these), so that it does not take the side of a cbz or cbnz that the value rules out: a root
# window that is refused before the vote loads kIOReturnBadArgument there and leaves on "not 0" further down. Only movz and movk make a constant. Any
# other instruction that names a register in a place where it could write it makes it unknown, and with an unknown value the walk takes both sides.
decided=set() # (address, register, value) of each jump that a constant decided; damage.py breaks each of them
def constants(known,ins):
    known=dict(known); to=ins&31
    if ins&0x7f800000 in (0x52800000,0x72800000): # movz, movk
        at=16*(ins>>21&3); value=(ins>>5&0xffff)<<at
        if ins&0x20000000: value=known[to]&~(0xffff<<at)|value if to in known else None
        known.pop(to,None)
        if 19<=to<=28 and value is not None:known[to]=value if ins>>31 else value&0xffffffff
        return frozenset(known.items())
    one=ins>>26&7==0b100 or ins>>25&7==0b101 or ins&0x3b000000==0x39000000 # arithmetic, or load and store at a fixed offset: at most Rd or Rt
    for at in (0,) if one else (0,5,10,16): # Rd or Rt, Rn (written back), Rt2, Rs; casp also writes the one after Rs
        known.pop(ins>>at&31,None); known.pop((ins>>at&31)+1,None)
    return frozenset(known.items())
def unasked(start,goals): # where this function can start one of the goals without having asked, or leave after it has asked without saying that it is over
    words,todo,seen,hits=code[start],[(0,frozenset(),False)],set(),[]
    while todo:
        i,known,asked=todo.pop()
        if (i,known,asked) in seen or i>=len(words):continue # past the end: behind a call that does not return
        seen.add((i,known,asked))
        ins=words[i]
        to=direct(start+4*i,ins)
        if to==vote:asked=True
        elif to==done:asked=False
        elif to in goals and not asked:hits.append(hex(start+4*i))
        if ins>>26==0b000101:
            if start<=to<start+4*len(words):todo.append(((to-start)//4,known,asked))
            elif asked:hits.append(hex(start+4*i))
            continue
        if ins&0xfe000000==0xd6000000: # to a register: a call goes on, a return ends, a jump could go anywhere
            kind=ins>>21&7
            assert kind in (1,2),('indirect jump',hex(start+4*i))
            if kind==2:
                if asked:hits.append(hex(start+4*i))
                continue
        if ins&0xffe0001f==0xd4200000:continue # brk
        if ins&0x7e000000==0x34000000: # cbz, cbnz
            value=dict(known).get(ins&31)
            if value is not None:
                decided.add((start+4*i,ins&31,value))
                zero=not (value if ins>>31 else value&0xffffffff)
                todo.append((i+relative(ins,5,19) if zero!=bool(ins>>24&1) else i+1,known,asked))
                continue
            todo.append((i+relative(ins,5,19),known,asked))
        elif ins&0xff000000==0x54000000:todo.append((i+relative(ins,5,19),known,asked)) # b.cond
        elif ins&0x7e000000==0x36000000:todo.append((i+relative(ins,5,14),known,asked)) # tbz, tbnz
        elif to is None:known=constants(known,ins) # jumps and calls write none of the ten
        todo.append((i+1,known,asked))
    return hits
vote,done=find('_pong_memvote_disk'),find('_pong_memvote_ufs_done')
data=['_pong_data_read','_pong_data_extent','_pong_data_sector']
requests=set().union(*map(users,data))
assert all(map(users,data)) and not {find(x) for x in data}&requests
compare=find('checkDepthLocked') # reads a sample at boot and for kern.pong_ufs_depth, the only batch without a vote
windows=users('readBatch')-{find('_pong_data_read'),compare}
assert windows and users('writeBatch')=={find('_pong_data_extent')}
starts={find(x) for x in data+['readBatch','writeBatch','hostRead4kLocked','hostScsiDir']}
for start in requests|windows|users('_pong_memvote_disk'):assert unasked(start,starts)==[],(symbols[start],unasked(start,starts))
inside={find(x) for x in data+['readBatch','writeBatch','validateReads','validateWrites','drainReads','hostRead4kLocked','hostScsiDir',submit,validate]}
assert users('_pong_memvote_disk')>=requests|windows and not users('_pong_memvote_disk')&inside
# Whoever asks also says when it is over (on every way out, see unasked), or the memory would stay fast for good. Nobody else does.
assert users('_pong_memvote_ufs_done')==users('_pong_memvote_disk'),'a memory vote without an end, or an end without a vote'
print('PASS memory vote before every Data request',[min(symbols[x]) for x in requests],'and root window',[min(symbols[x])[:60] for x in windows],'and in no transfer')
# The queries about WriteBooster (kern.pong_ufs_wb, kern.pong_ufs_wb_on): the same proof of the doorbell as for the batches, on their own function.
q1,q2=calls_to('sendQuery','validateQuery')
qdrain,=calls_to('sendQuery','drainReads')
assert q1<q2<qdrain
assert len(calls_to('validateQuery','denyPacket'))==3
doorbell(q2)
# The gate's no: the very next instruction is tbz w0,#0 or cbz w0, and where it jumps to, the first call is the denial.
gate,=calls_to('validateQuery','queryOK')
no=word(gate+4)
assert no&0xfff8001f==0x36000000 or no&0xff00001f==0x34000000,hex(no)
va=gate+4+4*relative(no,5,14 if no>>24==0x36 else 19)
while direct(va,word(va)) is None:
    assert word(va)>>26&7!=0b101,('jump on the way to the denial',hex(va)) # the group of all jumps
    va+=4
assert word(va)>>26==0b100101 and direct(va,word(va))==find('denyPacket')
# Nobody else sends one: all ways up from sendQuery end in the two entries, and only the two sysctls call these.
callers={}
for start,words in code.items():
    for i,ins in enumerate(words):
        to=direct(start+4*i,ins)
        if to is not None and not start<=to<start+4*len(words):callers.setdefault(to,set()).add(start)
def exact(name):
    va,=[va for va,names in symbols.items() if name in names]
    return va
entries={exact('_pong_ufs_wb_format'):exact('_sysctl_pong_ufs_wb'),exact('_pong_ufs_wb_set'):exact('_sysctl_pong_ufs_wb_on')}
above,todo=set(),[find('sendQuery')]
while todo:
    va=todo.pop()
    if va in above:continue
    above.add(va)
    if va in entries:continue
    assert callers.get(va),('nobody calls',symbols[va])
    todo+=callers[va]
assert set(entries)<=above and all(callers[va]=={by} for va,by in entries.items())
assert callers[find('validateQuery')]=={find('sendQuery')} and callers[find('queryOK')]=={find('validateQuery')}
for key in (b'pong_ufs_wb',b'pong_ufs_wb_on',b'query packet',b'query UTRD',b'query doorbell',b'PONG_UFS WriteBooster'):
    assert key+bytes(1) in raw or key in raw and b' ' in key,key
print('PASS linked query, queryOK and its no, three denials, two validators, ordered doorbell, drain, reached only from the two sysctls')
'''


def compare(text, products):
    """compare.py against the finished base45d run; base45d's own was against merge7p. `products`: linked archives that may and must differ from it."""
    return swap(text,
                ("rows(t/'parent'/f.name,'merge7p')", "rows(t/'parent'/f.name,'base45d')"),
                ("KERNEL={'kernel.macho','libPongGpu.a','libNativeLegacyDisplay.late.a','build-report.json'}", 'KERNEL={' + ','.join(map(repr, products)) + '}'),
                ("# merge7p's own HID build", "# base45d's own HID build"),
                ("for base,rep in [('merge7p',a)", "for base,rep in [('base45d',a)"),
                ("if base=='merge7p' else", "if base=='base45d' else"),
                ('both button objects identical to merge7p', 'both button objects identical to base45d'),
                # base45d lacks three patches of merge7p, has one that merge7p lacks, and the same start-up programs; here no board file may go, and the
                # driver bundle is another one
                ("    assert [sorted(a.keys()-b.keys()),sorted(b.keys()-a.keys())]==([['patches/xnu-12377/pong-dyld-flags-commpage.patch', "
                 "'patches/xnu-12377/pong-metal-observe.patch', 'patches/xnu-12377/pong-systrace.patch'],['patches/xnu-12377/pong-page-attributes.patch']] "
                 "if k=='board' else [[],[]])\n", "    assert a.keys()<=b.keys()\n"),
                ("list(diff)==['owner-trust.bundle']", "list(diff)==['boot-shims.bin','owner-trust.bundle']"))


def addon_size(layout):
    """Length of the addon blob from layout.json ([offset, name, mode, size, packed] of each file), which must have no gaps."""
    pad = lambda n: (n + 7) & ~7  # noqa: E731
    ends = [at + 24 + pad(name) + pad(packed) for at, name, _, _, packed in layout]
    assert layout[0][0] == 24 and ends[:-1] == [entry[0] for entry in layout[1:]]
    return ends[-1]


def boot(text, before, now):
    """test-boot.py proves with the exact length that it runs on the whole staged blob. The V2 bundle is another one than base45d's, so the length is
    too: it comes from layout.json, not from the blob, and the same rule must give base45d's number for base45d's layout."""
    return swap(text,
                (f'assert(blob.size()=={addon_size(before)});', f'assert(blob.size()=={addon_size(now)});'),
                # The accelerator hangs below a node "sgx" since it has a name for System Information.
                ('std::string plugin,registered;int count=0;', 'std::string plugin,registered,name;int count=0;IOService *parent=nullptr;'),
                ('bool attach(IOService *){return true;}', 'bool attach(IOService *to){parent=to;return true;}'),
                (' void registerService(){registered=plugin;', ' bool setProperty(const char *,int,int){return true;} void setName(const char *n){name=n;}\n void registerService(){registered=plugin;'),
                (' assert(installed==v2&&', ' assert(accelerator.parent->name=="sgx"&&accelerator.parent->count==1&&accelerator.parent->parent==&device);\n assert(installed==v2&&'))


def dev5(text):
    """check-dev5.py holds the storage sources and their staged copies against storage-pmos.sha256, 29 files so far: PongWriteIO.inc is the 30th,
    PmosQuery.h, PongQuery.inc and PongTurn.h are the 31st to 33rd, PongRest.inc the 35th, RootVolumeName.h the 36th."""
    return swap(text, ("assert len(rows)==(29 if n=='pmos' else 21)", "assert len(rows)==(36 if n=='pmos' else 21)"))
