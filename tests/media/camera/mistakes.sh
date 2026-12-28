#!/bin/zsh
# mistakes.sh [PART/OF] [WORDS]: breaks a copy of the camera driver on purpose, one place at a time; the tests have to notice each. Some
# minutes for all, so 1/4 is every fourth. WORDS: only the mistakes whose names contain them. Used by ../run.sh camera-mistakes.
unsetopt bg_nice; renice -n 15 $$ >/dev/null
here=${0:A:h}; gpu=$here/../../../image/package/Gpu
part=1 of=1; [[ $1 == <->/<-> ]] && { part=${1%/*}; of=${1#*/}; shift; }
only=$1
work=$(mktemp -d "${TMPDIR:-/tmp}/pong-mistakes.XXXXXX") || exit 1
trap 'rm -rf $work' EXIT
flags=(-std=gnu11 -w)
typeset -i seen=0 made=0
take() {                # is it this one's turn? Four at a time.
    [[ $1 == *$only* ]] || return 1
    (( seen++%of==part-1 )) || return 1
    while (( ${#jobstates} >= 4 )); do sleep .05; done
    made+=1
}
# bad NAME [route|pipe|header|part] OLD NEW: without a file it is the core. node NAME CAMERA FILE OLD NEW: found by device/device.c.
bad() { take "$1" || return 0; one $work/$made "$@" >$work/$made.txt 2>&1 & }
node() { take "$1" || return 0; one_node $work/$made "$@" >$work/$made.txt 2>&1 & }
change() {              # directory, name, file, old, new
    mkdir -p $1; cp $gpu/PongCamera*(.) $1/
    python3 -I - $1/$3 "$4" "$5" <<'PY' || { print "FAIL mistake '$2' does not apply"; return 1; }
import sys
path, old, new = sys.argv[1:]
text = open(path).read()
if text.count(old) != 1:
    sys.exit(f'{text.count(old)} matches')
open(path, 'w').write(text.replace(old, new))
PY
}
limit() { perl -e 'alarm shift; exec @ARGV or exit 127' "$@"; }
one() {
    local d=$1 name=$2 file=PongCameraCore.c c; shift 2
    case $1 in route) file=PongCameraRoute.h; shift;; pipe) file=PongCameraPipe.h; shift;; header) file=PongCamera.h; shift;; part) file=PongCameraPart.h; shift;; esac
    change $d "$name" $file "$1" "$2" || return
    clang $flags -O2 -I$d -o $d/t $here/test.c && clang $flags -I$d -o $d/facts $here/facts.c || { print "FAIL mistake '$name' does not compile"; return; }
    # First the short run, then the numbers (the model shares the code's register numbers, numbers-*.txt do not), then every fault at every
    # place. In the short run the camera that the mistake is about comes first.
    local first=all; [[ $name == main:* ]] && first=main
    if limit 200 $d/t $first quick >$d/out 2>&1; then
        for c in back front main; do $d/facts $c | diff $here/numbers-$c.txt - >$d/out || { caught $d "$name" "other numbers: $(sed -n 2p $d/out | cut -c1-90)"; return; }; done
        limit 700 $d/t >$d/out 2>&1 && { print "FAIL mistake '$name' was not caught"; return; }
    fi
    caught $d "$name" "$(grep -m1 FAIL $d/out | sed 's/.*media\/*//' | cut -c1-110)"
}
one_node() {
    local d=$1 name=$2 camera=$3
    change $d "$name" $4 "$5" "$6" || return
    clang $flags -O2 -g -DFAST=5 -I$here/device/shim -I$d -o $d/t $here/device/device.c || { print "FAIL mistake '$name' does not compile"; return; }
    limit 240 $d/t $camera >$d/out 2>&1 && { print "FAIL mistake '$name' was not caught"; return; }
    caught $d "$name" "$(grep -m1 FAIL $d/out | sed 's/.*media\/*//' | cut -c1-110)"
}
caught() { print -r "caught: $2 -- ${3:-it never ends}"; rm -rf $1; }

bad "wrong millivolts" part "of(c,1056,1104,1104)" "of(c,1064,1104,1104)"
bad "a door for MMCX" "    case CamVoteMxc:
        ok=" "    case CamVoteMmcx: ok=true; break;
    case CamVoteMxc:
        ok="
bad "MXC may go down" "value>c->item[CamItemMxc].before[0];" "true;"
bad "MXC put back to its old level" "        else s->now[0]=vote_read(c,CamVoteMxc,0);" "        else {tcs(c,c->address[0],s->before[0],NULL);s->now[0]=vote_read(c,CamVoteMxc,0);}"
bad "a rail left on" part "{Wait,2},{RailOff,RailCore}}}," "{Wait,2}}},"
bad "reset released before the last rail" part "{Rail,RailAnalog},{Rail,RailIo},{BusPins,0},{MclkPin,0},{MclkOn,0},{ResetHigh,0}" "{Rail,RailAnalog},{ResetHigh,0},{Rail,RailIo},{BusPins,0},{MclkPin,0},{MclkOn,0}"
bad "no bus clock check" "    if ((c->gcc_ahb&(1u|CBCR_OFF))!=1)" "    if (0)"
bad "I2C block before its clocks" "    if (!phase(c,\"clocks-on\",false)) return false;" "    rd(c,cci(c),CciVersion);"
bad "power switch off with clocks running" "    phase(c,\"clocks-off\",false);" "    titan_off(c);"
bad "reset pin not put back" "        if (CamItemPinMclk+i==CamItemPinReset) set(" "        if (0) set("
bad "a pin left in its camera function" "        set(c,CamTlmm,pin_reg(c,i),c->item[CamItemPinMclk+i].before[0],~0u);" ""
bad "verdict without a look" "s->end=c->bad ? CamLost : same(c,n) ?" "s->end=1 ?"
bad "a sleep slot" "enum {TcsIrq=0xd00, TcsPending=0xd04, TcsAck=0xd08," "enum {TcsIrq=0x14e0, TcsPending=0x14e4, TcsAck=0x14e8,"
bad "a neighbour's clock" "RcgMclk=0x15038" "RcgMclk=0x15054"
bad "wrong slave address" part "of(c,0x2d,0x10,0x10)" "of(c,0x5a,0x10,0x10)"
bad "voting slot not restored" "    for (unsigned i=0;i<3;i++) set(c,CamRsc,t+TcsCmd+4*i,saved[i],~0u);" ""
bad "a pin more" "    CAM_PIN_LIST_BACK(PIN_BACK)" "    CAM_PIN_LIST_BACK(PIN_BACK) PIN_BACK(x,116)"
# The picture path: clocks.
bad "PLL0 off while clocks still run from it" pipe "if (c->bad || (cfg&CFG_PARENT) || (cmd&RCG_BUSY)) return" "if (0) return"
bad "a new clock setting that never loaded" pipe " || (cmd&RCG_BUSY)) return" ") return"
bad "PLL0 used without a lock" pipe "    while (!c->bad && !(rd(c,CamCc,PllMode)&PLL_LOCKED)) {" "    while (0) {"
bad "PLL0's old words not put back" pipe "wr(c,CamCc,4*i,p->pll_before[i]);" ";"
bad "PLL0 at another rate" pipe "{PllL,0x4444003e}" "{PllL,0x4444004e}"
bad "a clock too fast" part "case CamItemRcgLite: case CamItemRcgCsid: return 0x301;" "case CamItemRcgCsid: return 0x301; case CamItemRcgLite: return 0x201;"
bad "write engine at the slow bus clock" pipe "!rcg_on(c,NocRcg,rcg_fast(c,NocRcg)) || " ""
# Memory and the SMMU.
bad "one piece more is mapped" route "leaf>=g->pieces) return 0" "leaf>g->pieces) return 0"
bad "one piece less is mapped" route "leaf>=g->pieces) return 0" "leaf>=g->pieces-1) return 0"
bad "pages in the wrong order" route "cam_hw_frame_page(c->sensor,slot,leaf/4)+CAM_LEAF*(leaf%4)" "cam_hw_frame_page(c->sensor,slot,leaf/4)+CAM_LEAF*(3-leaf%4)"
bad "pages read only" route "|3ull<<53|0xf43;" "|3ull<<53|0xfc3;"
bad "tables stay in the cache" route "    cam_hw_flush(t,bytes);" ""
bad "no wait for the SMMU" route "    return poll(c,CamSmmu,CB(claim.bank)+CbTlbStatus,~0u,0,20000,\"SMMU did not finish\");" "    return !c->bad;"
bad "old translations stay" route "    wr(c,CamSmmu,CB(claim.bank)+CbTlbiAsid,CAM_STREAMS);" ""
bad "all streams of the SoC" route "#define CAM_STREAM_MASK 0x460u" "#define CAM_STREAM_MASK 0x7fffu"
bad "only one of the streams" route "#define CAM_STREAM_MASK 0x460u" "#define CAM_STREAM_MASK 0x000u"
bad "streams led in before the bank is on" route "    set(c,CamSmmu,cb+CbSctlr,SCTLR_VALUE,SCTLR_MASK);
    if (!route_image(c,true) || !route_anchors(c)) return false;" "    set(c,CamSmmu,S2CR(claim.slot),claim.bank,~0u);set(c,CamSmmu,SMR(claim.slot),SMR_CAMERA,~0u);set(c,CamSmmu,SMR(claim.slot),0,~0u);
    set(c,CamSmmu,cb+CbSctlr,SCTLR_VALUE,SCTLR_MASK);
    if (!route_image(c,true) || !route_anchors(c)) return false;"
bad "a bank that someone uses" route "            if (!used[b] && !rd(c,CamSmmu,CBAR(b)) && !rd(c,CamSmmu,CBA2R(b)) && " "            if (b==FirstBank+5 || "
bad "a write to a strange group" route "    if (write) return false;
    switch" "    if (write && offset!=SMR(3)) return false;
    switch"
bad "no lease on the SMMU" route "    if (!cam_hw_route_lease()) return stop(c,\"the SMMU is held by another driver\",CamSmmu,0,0,0);" ""
bad "faults not looked at" route "    if (!f) return true;" "    return true;"
bad "a fault not cleared" route "    wr(c,CamSmmu,CB(claim.bank)+CbFsr,f);" ""
bad "tables left in the bank" route "    wide(c,CbTtbr0,0,true);" ""
bad "route taken away while the camera has power" "    phase(c,\"clocks-off\",false);" "    if (undone(c,CamItemRoute)) {route(c,route_withdraw);settle(c);}
    phase(c,\"clocks-off\",false);"
# Sensor, receiver, write engine, frames.
bad "write engine without its last check" pipe "    if (!route(c,route_check)) return false;            // all of it once more, then the switch" ""
bad "write engine on before its route" pipe " || !phase(c,\"smmu-route\",true) || !route(c,route_install)) return false;" ") return false; route_tables(c,1);"
bad "write engine reads ahead" pipe "    set(c,CamIfe,WmPrefetch,0,~0u);" "    set(c,CamIfe,WmPrefetch,1,~0u);"
bad "frames move on by themselves" pipe "    set(c,CamIfe,WmIncrement,0,~0u);" "    set(c,CamIfe,WmIncrement,c->shape.frame,~0u);"
bad "memory written in the counting step" "    if (slots && !engine_on(c)) return false;" "    if (!slots) memory(c,1); if (!engine_on(c)) return false;"
bad "the first frame may be a real picture" "if (op==CamOpFrame && !cam_get(c->sensor,CamPattern) && " "if (0 && "
bad "sensor not stopped" pipe "        if (c->cci_open) sensor_write(c,0x0100,0,1);" ""
bad "write engine off in the middle of a frame" pipe "        cam_hw_ms(70);
    }
    if (p->stream_on) {
        p->stream_on=false;
        phase(c,\"stream-off\",false);
        if (c->cci_open) sensor_write(c,0x0100,0,1);
        settle(c);
        cam_hw_ms(40);" "    }
    if (p->stream_on) {
        p->stream_on=false;
        phase(c,\"stream-off\",false);
        if (c->cci_open) sensor_write(c,0x0100,0,1);
        settle(c);"
bad "a frame that someone reads is written over" pipe " && !__atomic_load_n(&ring->held[s],__ATOMIC_SEQ_CST)) next=s;" ") next=s;"
bad "the newest frame is written over" pipe "s!=slot && s+1!=latest && " "s!=slot && "
bad "a frame with holes is shown" pipe "if (p->leaves+padding/CAM_LEAF<g->pieces) p->partial++;" "if (0) p->partial++;"
bad "a frame read from the cache" pipe "    unsigned n=0;
    cam_hw_flush(b,c->shape.frame);" "    unsigned n=0;"
bad "receiver errors ignored" pipe "    if (p->crc) return stop(" "    if (0) return stop("
bad "lanes in another order" part ": 3u|0x3210u<<4)" ": 3u|0x3201u<<4)"
bad "a wrong lane value" pipe "{0x1c,0x0a},{0x14,0x60},{0x3c,0xb8},{0x04,0x0c},{0x20,0},{0x08,SETTLE},{0x10,0x52}};
static" "{0x1c,0x0a},{0x14,0x60},{0x3c,0xb9},{0x04,0x0c},{0x20,0},{0x08,SETTLE},{0x10,0x52}};
static"
bad "another receiver" "[CamCsid]=0x0acc6000" "[CamCsid]=0x0acca000"
bad "another write engine" "WmCfg=0x400, WmAddress=0x404" "WmCfg=0x500, WmAddress=0x504"
bad "a streaming limit that is not one" pipe "(limit && p->frames+1>=limit)" "(0 && limit)"
# The second camera: its power list first.
bad "front: digital rail before the analog one" part "{ResetLow,0},{Rail,RailAnalog},{Rail,RailCore},{Rail,RailIo}" "{ResetLow,0},{Rail,RailCore},{Rail,RailAnalog},{Rail,RailIo}"
bad "front: a rail left on" part "{{MclkOff,0},{ResetLow,0},{Wait,1},{RailOff,RailIo},{RailOff,RailCore},{RailOff,RailAnalog}}},
        // The IMX615 record" "{{MclkOff,0},{ResetLow,0},{Wait,1},{RailOff,RailIo},{RailOff,RailCore}}},
        // The IMX615 record"
bad "front: a rail left on, stock order" part "{{MclkOff,0},{ResetLow,0},{Wait,1},{RailOff,RailIo},{RailOff,RailCore},{RailOff,RailAnalog}}},
    },{" "{{MclkOff,0},{ResetLow,0},{Wait,1},{RailOff,RailIo},{RailOff,RailAnalog}}},
    },{"
bad "front: rails off while reset is high" part "{{MclkOff,0},{ResetLow,0},{Wait,1},{RailOff,RailIo},{RailOff,RailCore},{RailOff,RailAnalog}}},
        // The IMX615 record" "{{MclkOff,0},{RailOff,RailIo},{RailOff,RailCore},{RailOff,RailAnalog},{ResetLow,0},{Wait,1}}},
        // The IMX615 record"
bad "front: reset released before the rails" part "{{ResetLow,0},{Rail,RailAnalog},{Rail,RailCore}" "{{ResetHigh,0},{Rail,RailAnalog},{Rail,RailCore}"
bad "front: no wait after the reset" part "{Wait,1},{ResetHigh,0},{Wait,10}}," "{Wait,1},{ResetHigh,0}},"
bad "front: 2912 mV, which reset the phone" part "of(c,2800,2904,2800)" "of(c,2800,2912,2800)"
bad "front: 1200 mV on the digital rail" part "of(c,1056,1104,1104)" "of(c,1056,1200,1104)"
bad "front: the back's rails" part "of(c,1056,1104,1104)" "of(c,1056,1056,1104)"
bad "front: the back's lanes" part "of(c,CamPhy,CamPhy5,CamPhy1);" "of(c,CamPhy,CamPhy,CamPhy1);"
bad "front: receiver listens to the back's lanes" part "of(c,2,5,1);" "of(c,2,2,1);"
bad "front: clock of the back's lanes" part "of(c,ClkPhy,ClkPhy5,ClkPhy1)" "of(c,ClkPhy,ClkPhy,ClkPhy1)"
bad "front: timer of the back's lanes" part "of(c,RcgTimer,RcgTimer5,RcgTimer1)" "of(c,RcgTimer,RcgTimer,RcgTimer1)"
bad "front: the back's I2C bus" part "of(c,CamCci,CamCci0,CamCci0)" "of(c,CamCci,CamCci,CamCci0)"
bad "front: clock of the back's I2C bus" part "of(c,ClkCci,ClkCci0,ClkCci0)" "of(c,ClkCci,ClkCci,ClkCci0)"
bad "front: slave address with its read/write bit" part "of(c,0x2d,0x10,0x10)" "of(c,0x2d,0x20,0x10)"
bad "front: another block for the lanes" "[CamPhy5]=0x0acee000" "[CamPhy5]=0x0acec000"
bad "front: another I2C block" "[CamCci0]=0x0ac15000" "[CamCci0]=0x0ac17000"
bad "front: a neighbour's clock" "RcgMclk5=0x1508c" "RcgMclk5=0x15070"
bad "front: a pin of the main camera's bus" header "X(CamPinFrontSda,110) X(CamPinFrontScl,111)" "X(CamPinFrontSda,112) X(CamPinFrontScl,113)"
bad "front: hardware control where Linux has none" part "of(c,true,false,false)" "of(c,true,true,false)"
bad "front: a register of the front open to the back" "{CamCc,true,RcgMclk5,RcgMclk5+4,OnlyFront}" "{CamCc,true,RcgMclk5,RcgMclk5+4,All}"
bad "front: a mirrored picture" pipe "sensor_write(c,0x0101,3,1);                         // turned by 180 degrees, not mirrored" "sensor_write(c,0x0101,2,1); // turned by 180 degrees, not mirrored"
bad "front: a gain that is no code" part "1024-(32768+gain/2)/gain" "gain"
bad "front: exposure longer than a frame" part "8,7558,2290" "8,7606,2290"
bad "front: handed out from its first line" part ".height=2464,.step=0x01000000,.skip=1" ".height=2464,.step=0x01000000,.skip=0"
bad "front: a table too few" part "s.tables=(s.pieces+511)/512;" "s.tables=s.pieces/512;"
bad "front: frames too close together" part ".height=2464,.step=0x01000000" ".height=2464,.step=0x00800000"
bad "front: padding taken for picture" pipe "p->by_frame && !last_line(c,slot) ? g->line : g->stride" "g->stride"
bad "front: a wrong value in the start table" pipe "sensor_bytes(c,front_init,COUNT(front_init))" "sensor_bytes(c,front_init,COUNT(front_init)-1)"
# The main camera: rails, buses, trios.
bad "main: digital rail before the analog one" part "{Rail,RailCustom},{Rail,RailAnalog},{Rail,RailCore},{Rail,RailIo},{BusPins,0}" "{Rail,RailCustom},{Rail,RailCore},{Rail,RailAnalog},{Rail,RailIo},{BusPins,0}"
bad "main: a rail left on" part "{RailOff,RailAnalog},{RailOff,RailCustom}}},
        // The IMX890 record" "{RailOff,RailAnalog}}},
        // The IMX890 record"
bad "main: a rail left on, stock order" part "{RailOff,RailAnalog},{RailOff,RailCustom}}},
    }};" "{RailOff,RailAnalog}}},
    }};"
bad "main: rails off while reset is high" part "{{ResetLow,0},{MclkOff,0},{RailOff,RailIo},{RailOff,RailCore},{RailOff,RailAnalog},{RailOff,RailCustom}}},
        // The IMX890 record" "{{MclkOff,0},{RailOff,RailIo},{RailOff,RailCore},{RailOff,RailAnalog},{RailOff,RailCustom},{ResetLow,0}}},
        // The IMX890 record"
bad "main: reset released before the last rail" part "{Rail,RailIo},{BusPins,0},{MclkPin,0},{Wait,1},{ResetHigh,0}" "{ResetHigh,0},{Rail,RailIo},{BusPins,0},{MclkPin,0},{Wait,1}"
bad "main: the EEPROM's 1856 mV" part "of(c,0,0,1780)" "of(c,0,0,1856)"
bad "main: the EEPROM's 2960 mV for the motor" part "of(c,0,0,2800)" "of(c,0,0,2960)"
bad "main: the front's analog rail" part "of(c,2800,2904,2800)" "of(c,2800,2904,2904)"
bad "main: one voltage more is possible" part "of(c,1056,1104,1104)" "of(c,1056,1104,1112)"
bad "main: the front's bus" part "return of(c,0,0,1);" "return 0;"
bad "main: another block for the trios" "[CamPhy1]=0x0ace6000" "[CamPhy1]=0x0ace4000"
bad "main: the front's trios" part "of(c,CamPhy,CamPhy5,CamPhy1);" "of(c,CamPhy,CamPhy5,CamPhy5);"
bad "main: receiver listens to the front" part "of(c,2,5,1);" "of(c,2,5,5);"
bad "main: receiver takes the trios for lanes" part "2u|0x210u<<4|1u<<24" "2u|0x210u<<4"
bad "main: four lanes" part "2u|0x210u<<4|1u<<24" "3u|0x210u<<4|1u<<24"
bad "main: trios in another order" part "2u|0x210u<<4|1u<<24" "2u|0x201u<<4|1u<<24"
bad "main: a neighbour's clock" "RcgMclk1=0x1501c" "RcgMclk1=0x15000"
bad "main: clock of the front's trios" part "of(c,ClkPhy,ClkPhy5,ClkPhy1)" "of(c,ClkPhy,ClkPhy5,ClkPhy5)"
bad "main: a pin of the back's bus" header "X(CamPinMainSda,112)" "X(CamPinMainSda,114)"
bad "main: data and clock of its bus swapped" header "X(CamPinMainSda,112) X(CamPinMainScl,113)" "X(CamPinMainSda,113) X(CamPinMainScl,112)"
bad "main: another reset pin" header "X(CamPinMainReset,24)" "X(CamPinMainReset,25)"
bad "main: hardware control where Linux has none" part "of(c,true,false,false)" "of(c,true,false,true)"
bad "main: a register of the main camera open to the front" "{CamCc,true,RcgMclk1,RcgMclk1+4,OnlyMain}" "{CamCc,true,RcgMclk1,RcgMclk1+4,All}"
bad "main: its bus open to the front" "CCI_BUS(CamCci0,1,OnlyMain)" "CCI_BUS(CamCci0,1,OnCci0)"
bad "main: a wrong trio value" pipe "{0x26c,0x3d}" "{0x26c,0x2d}"
bad "main: the row for slower links" pipe "{0x278,0x45}" "{0x278,0x55}"
bad "main: the first trio's value for all" pipe "t && rate[i].reg==0x274 ? 0x07 : rate[i].value" "rate[i].value"
bad "main: no wait inside the trios" pipe "        if (all[i].reg==0x268 || all[i].value==0xef) cam_hw_us(100);
        else if (all[i].reg==0x2f0) cam_hw_us(2);" ""
bad "main: no wait for the trios' reset" pipe "    cam_hw_ms(4);
    for (unsigned t=0;t<3;t++) c->pipe.trio[t]" "    for (unsigned t=0;t<3;t++) c->pipe.trio[t]"
bad "main: trios left in reset" pipe "    wr(c,phy(c),PHY(0),0x0e);                           // out" "    // out"
bad "main: settle time of the back" part "m ? 28 : f ? 29 : 30" "f ? 29 : 30"
bad "main: a mirrored picture" pipe "    sensor_write(c,0x0101,3,1);                         // turned by 180 degrees, not mirrored" "    sensor_write(c,0x0101,is_main(c) ? 0 : 3,1); // turned by 180 degrees, not mirrored"
bad "main: gain in the front's scale" part "16384-(524288+gain/2)/gain" "1024-(32768+gain/2)/gain"
bad "main: exposure longer than a frame" part "8,3764,1148" "8,3812,1148"
bad "main: handed out from its first line" part ".height=3072,.step=0x01000000,.skip=1" ".height=3072,.step=0x01000000,.skip=0"
bad "main: frames too close together" part ".height=3072,.step=0x01000000" ".height=3072,.step=0x00800000"
bad "main: tables for the front's size" header "(sensor)==CamMain ? 8u : 5u" "(sensor)==CamMain ? 5u : 5u"
bad "main: a wrong value in the start table" pipe "sensor_bytes(c,main_mode,COUNT(main_mode))" "sensor_bytes(c,main_mode,COUNT(main_mode)-1)"
bad "main: a slow receiver is not said" "    if (is_main(c) && p->rx_irq&RX_TROUBLE) at" "    if (0) at"
bad "main: marks stay in the cache" pipe "        cam_hw_flush_each(b,c->shape.frame,CAM_LEAF);" ""
# Its focus motor.
bad "main: motor on without being asked" pipe "    if (!to || c->bad) return !c->bad;" "    if (c->bad) return false;"
bad "main: the motor's rail left on" "        rail_off(c,RailFocus);" ""
bad "main: motor off before the lens is back" pipe "    for (uint32_t at=c->focus&~63u;motor_go(c,at) && at;at-=64) cam_hw_ms(1);" ""
bad "main: motor not asleep before its rail goes off" pipe "    motor_write(c,2,0x40,1);" ""
bad "main: the lens knocks" pipe "at+=64) {             // in small steps" "at+=512) {             // in small steps"
bad "main: no wait for the motor" pipe "    cam_hw_ms(40);                                      // Linux" "    // Linux"
bad "main: position in the wrong bits" pipe "motor_write(c,0,position<<4,2)" "motor_write(c,0,position,2)"
bad "main: a motor without power is spoken to" pipe "const uint32_t focus=c->focus ? cam_get(c->sensor,CamFocus) : 0;" "const uint32_t focus=is_main(c) ? cam_get(c->sensor,CamFocus) : 0;"
bad "main: the front has a motor" part "\"focus\",0,m ? 4095 : 0,0" "\"focus\",0,4095,0"
# And all together.
bad "both: frames of the back given out as the front's" pipe "    struct cam_ring *const ring=&rings[sensor];
    const struct cam_shape g=cam_shape(sensor);" "    struct cam_ring *const ring=&rings[0];
    const struct cam_shape g=cam_shape(sensor);"
bad "both: settings of one for the other" pipe "__atomic_store_n(&chosen[sensor][option],value,__ATOMIC_RELAXED);" "__atomic_store_n(&chosen[0][option],value,__ATOMIC_RELAXED);"
bad "both: one goes on while the other one's rail is stuck" "    if (c->spent || shared.spent) return ENXIO;" "    if (c->spent) return ENXIO;"
# The device nodes and the sysctls.
node "every account may open" back PongCameraDevice.h "    if (!camera_user()) return EPERM;
    const unsigned sensor=(unsigned)minor(dev);
    if (sensor>=CamSensors) return ENXIO;
    lck_mtx_lock(&device_lock);
    int error=0;" "    const unsigned sensor=(unsigned)minor(dev);
    if (sensor>=CamSensors) return ENXIO;
    lck_mtx_lock(&device_lock);
    int error=0;"
node "every account may read" front PongCameraDevice.h "    if (!camera_user()) return EPERM;
    const unsigned sensor=(unsigned)minor(dev);
    if (sensor>=CamSensors) return ENXIO;
    const struct cam_shape" "    const unsigned sensor=(unsigned)minor(dev);
    if (sensor>=CamSensors) return ENXIO;
    const struct cam_shape"
node "every account may write" front PongCameraDevice.h "    if (!camera_user()) return EPERM;
    const unsigned sensor=(unsigned)minor(dev);
    if (sensor>=CamSensors) return ENXIO;
    uint32_t value[2];" "    const unsigned sensor=(unsigned)minor(dev);
    if (sensor>=CamSensors) return ENXIO;
    uint32_t value[2];"
node "every account may switch auto" back PongCameraDevice.h "    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;" ""
node "every account may choose the camera" back PongCameraControl.c "    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value=(int)sensor_now();" "    int value=(int)sensor_now();"
node "a neighbour of 262" back PongCameraDevice.h "kauth_cred_getuid(who)==CameraUser" "kauth_cred_getuid(who)>=CameraUser-1"
node "node for everybody" front PongCameraDevice.h "0,0600," "0,0666,"
node "close leaves the sensor on" front PongCameraDevice.h "    device.open=false;
    cam_stop_stream();" "    device.open=true;"
node "close does not wait" back PongCameraDevice.h "i<50 && device.running" "i<0 && device.running"
node "a stop that is forgotten" back PongCameraDevice.h "    if (!camera_wanted()) cam_stop_stream(); " "    "
node "goes on in the dark" front PongCameraDevice.h " && !pong_panel_dark();
}" ";
}"
node "goes on without a reader" front PongCameraDevice.h "cam_hw_ns()-device.asked<CameraIdle && " ""
node "two programs" back PongCameraDevice.h "if (device.open || device.running) error=EBUSY;" "if (0) ;"
node "both cameras at once" pair PongCameraDevice.h "if (device.open || device.running) error=EBUSY;" "if ((device.open || device.running) && device.sensor==sensor) error=EBUSY;"
node "the other one while the first is stopping" pair PongCameraDevice.h "if (device.open || device.running) error=EBUSY;" "if (device.open) error=EBUSY;"
node "pictures through the other node" pair PongCameraDevice.h "!device.open || device.sensor!=sensor ? ENXIO" "!device.open ? ENXIO"
node "closing the other node ends the first" pair PongCameraDevice.h "    if (!device.open || (unsigned)minor(dev)!=device.sensor) {" "    if (!device.open) {"
node "a fourth camera" pair PongCameraDevice.h "    if (sensor>=CamSensors) return ENXIO;
    lck_mtx_lock(&device_lock);
    int error=0;" "    lck_mtx_lock(&device_lock);
    int error=0;"
node "one switch for all" pair PongCameraDevice.h "if (broken) device.choice[sensor]=-1;" "if (broken) for (unsigned i=0;i<CamSensors;i++) device.choice[i]=-1;"
node "the node runs what root has chosen" pair PongCameraDevice.h "    const unsigned sensor=device.sensor;                // stays" "    const unsigned sensor=sensor_now();                // stays"
node "chosen in the middle of an operation" front PongCameraControl.c "    if (!lck_mtx_try_lock(&camera_lock)) return EBUSY;
    __atomic_store_n(&chosen_sensor" "    lck_mtx_try_lock(&camera_lock);
    __atomic_store_n(&chosen_sensor"
node "no checks needed" front PongCameraDevice.h "error=choice>0 ? cam_run(c,checks[i]) : EAGAIN;" "error=0;"
node "checks without permission" back PongCameraDevice.h "else if (!device.choice[sensor] && (camera[sensor].passed&CAMERA_CHECKS)!=CAMERA_CHECKS) error=EAGAIN;" "else if (0) ;"
node "tries a broken camera again" front PongCameraDevice.h "if (broken) device.choice[sensor]=-1;" ""
node "an old picture" back PongCameraDevice.h "held=header.sequence!=device.seen;" "held=true;"
node "a picture that is never given back" front PongCameraDevice.h "            if (!error) error=uiomove(cam_frame_data(sensor,slot),(int)bytes,uio);
            cam_frame_release(sensor,slot);" "            if (!error) error=uiomove(cam_frame_data(sensor,slot),(int)bytes,uio);"
node "a pattern instead of the picture" front PongCameraDevice.h "choice==2 ? pattern : 0" "pattern"
node "settings of root lost" back PongCameraDevice.h "        cam_set(sensor,CamFrames,frames);" ""
node "exposure without limits" front PongCameraDevice.h "value[i]<k.low || value[i]>k.high" "0"
node "main: the front's node in the kernel" main PongCameraDevice.h '"pong-camera-main"};' '"pong-camera-front"};'
node "main: its switch is the front's" main PongCameraDevice.h "NULL,CamMain,camera_auto" "NULL,CamFront,camera_auto"
wait
for ((i=1; i<=made; i++)) cat $work/$i.txt
(( made )) || { print "FAILED  no mistake has that name"; exit 1; }
[[ $(cat $work/*.txt | grep -c '^caught: .* -- ..*') == $made ]] || { print "FAILED  not all of the $made mistakes were caught"; exit 1; }
print "ok      camera mistakes: all $made caught"
