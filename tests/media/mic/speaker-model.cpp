// Stand-ins for MMIO, memory and the ADSP peer. No device, firmware or filesystem IO.
// MIC is always set: with the microphone's part of the driver.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <cerrno>
#include <deque>
#include <vector>
#include <algorithm>
#include <cmath>
#include <string>
#include "QcomGlink.h"
#include "ShengGpr.h"
#include "ShengAudioReach.h"
using std::string;
static string scenario;
static bool is(const char *s){return scenario==s;}
static bool silent(){return scenario.find("silent")==0;}
static bool b0(){return scenario.rfind("b0",0)==0||scenario.rfind("silent_b0",0)==0;}
#ifdef BASELINE
constexpr unsigned lead=4;
#else
constexpr unsigned lead=12;
#endif
static bool live(){return is("silent_b0_trace");}
static unsigned extraUs;
static bool success(){return live()||is("manual_trace")||is("b0_trace")||is("slow_host")||
    is("manual_long")||is("silent_b0_long")||is("manual_edge")||
    is("ok")||is("silent")||is("silent_lag")||is("lag")||
    (is("wake_nak")||is("silent_wake_nak"))||is("status_nak")||is("sticky")||is("slow_pll")||is("slow_sws")||is("silent_9")||
    is("silent_ampe")||is("silent_b0")||is("silent_b0_off")||is("silent_b0_delay")||
    is("b0")||is("b0_delay")||is("b0_lag")||is("race");}
static uint64_t ticks;
static uint64_t ms(){return ticks/1000;}
static void (*sleeper)(unsigned);       // mic-test.cpp runs two threads in one virtual time
static void IODelay(unsigned n){if(sleeper){sleeper(n);return;}ticks+=n;assert(ms()<60000);}
static bool (*otherPeer)(const uint8_t *,uint32_t);
static void (*otherPump)();
static void IOSleep(unsigned n){IODelay(n*1000);}
#define IOLog printf
static bool console=true,denied;
static bool environment(){return console && !denied;}
#ifdef MIC
#include "PongMicLink.h"
static uint64_t mach_absolute_time(){return ticks;}
static void absolutetime_to_nanoseconds(uint64_t t,uint64_t *ns){*ns=t*1000;}
void mic_hw_fresh(const void *,size_t){}
#endif
static unsigned pong_gpu_state(){return 5;}
static unsigned pong_touch_state(){return 208;}
static constexpr unsigned PAGE_SIZE=16384,kernel_task=0,kIODirectionInOut=1,kIOMemoryPhysicallyContiguous=2,kIOMemoryMapperNone=4;
using IOOptionBits=unsigned;
using ppnum_t=unsigned;
using IOByteCount=uint64_t;
static uint64_t gPhysBase=0x800000000;
static bool pmap_valid_page(ppnum_t p){return p>=0x200000;}
struct IOMapper{static constexpr unsigned gSystem=0;};
struct IOBufferMemoryDescriptor{
    alignas(16) uint8_t data[16384];
    void release(){}
    uint64_t phys;
    static IOBufferMemoryDescriptor* inTaskWithOptions(unsigned,unsigned,unsigned,unsigned);
    uint64_t getPhysicalSegment(unsigned,IOByteCount *n,unsigned){*n=16384;return phys;}
    void *getBytesNoCopy(){return data;}
};
static IOBufferMemoryDescriptor pages[17];
static unsigned countPages;
IOBufferMemoryDescriptor* IOBufferMemoryDescriptor::inTaskWithOptions(unsigned,unsigned,unsigned size,unsigned align){
    assert(countPages<17&&size==16384&&align==size);
    auto p=&pages[countPages];
    p->phys=gPhysBase+0x8000*(++countPages);
    return p;
}
static bool held;
static bool pong_audio_route_lock(){assert(!held);held=true;return true;}
static void pong_audio_route_unlock(){assert(held);held=false;}
static unsigned regs[0x100000/4];
static unsigned cfg[130],latch[130],amp[256],writes,mutes;
static unsigned ear[256],earWrites,earWakes,earReads; // the second amplifier, at 0x34: kept simple
static bool talkEar;
static unsigned addr(unsigned p){return 0xf100000+p*4096;}
static uintptr_t map(uint64_t pa,unsigned n){
    if(pa==0x15000000){assert(n==0x100000);return pa;}
    assert(pa>=addr(1)&&pa<=addr(124)&&n==8);return pa;
}
static int pong_touch_ld32(uintptr_t a,uint32_t *v){
    unsigned r=a-0x15000000;assert(r<0x100000);*v=regs[r/4];return 0;
}
static int pong_touch_st32(uintptr_t a,uint32_t v){
    unsigned r=a-0x15000000;
    assert(held&&(r==0x800+4*108||r==0xc00+4*108||r==0x1000+4*9||r==0x1800+4*9||r/4096==137));
    regs[r/4]=(v==0x1027?0x21:v);return 0;
}
static int pong_touch_ld64(uintptr_t a,uint64_t *v){
    unsigned x,y;pong_touch_ld32(a,&x);pong_touch_ld32(a+4,&y);*v=x|(uint64_t(y)<<32);return 0;
}
static int pong_touch_st64(uintptr_t a,uint64_t v){
    pong_touch_st32(a,unsigned(v));pong_touch_st32(a+4,unsigned(v>>32));return 0;
}
static void s1(){
    auto w=[](unsigned off,unsigned val){regs[off/4]=val;};
    w(0x20,0x4c017e71);w(0x24,0x6000004b);w(0x28,0x5111);w(0,0x200406);
    auto sid=[&](int i,int s,int bank){w(0x800+4*i,0x80000000u|s);w(0xc00+4*i,bank);};
    sid(0,0,73);sid(112,0xe0,74);sid(111,0x5b6,6);sid(110,0x5a3,7);sid(109,0x1c01,8);
    w(0xc00+108*4,0x20000);
    if(is("overlap"))sid(95,0x00071800,19);
}
// Decode the physical bus edges including repeated START, byte ACK and read NACK.
static bool active,slaveHigh=true,masterHigh=true,clockHigh=true;
static unsigned bitno,byteNum,byteIn,regNo,highByte;
static bool reading,sawAmp,unmuted;
static unsigned wakes,engages,reads,afterEnable,irqs,injected;
static uint64_t wakeAt,resetAt;
static unsigned activeReads[256],autoSets,clears;
static void assertAmpe(){
    assert(!unmuted&&wakes&&!(amp[0]&0x11));
    amp[0]|=8;unmuted=true;++autoSets;
}
static unsigned observedNZ; static bool pcm();
static unsigned earResponse(){
    const bool awake=!(ear[0]&1);
    if(regNo==3)return is("pcm_ear_other")?0x1a73:0xb73;
    if(!awake)return regNo==0x14?2<<3:ear[regNo];
    ++earReads;
    if(is("pcm_ear_stops")&&observedNZ>2)return regNo==0x10?0x60:0xffff;
    if(regNo==0x10)return 0x56;
    if(regNo==0x11)return is("pcm_ear_never")?0x40:0x8044;
    if(regNo==0x13)return 0x810f;
    if(regNo==0x14)return 9<<3;
    return ear[regNo];
}
static unsigned response(){
    if(talkEar)return earResponse();
    bool awake=wakes&&!(amp[0]&1);
    bool delay=(is("lag")||is("silent_lag"))&&reads<=2;
    if(!awake){
        if(regNo==0x14&&is("never_down")&&wakes)return 9<<3;
        if(regNo==2&&is("setup_mismatch")&&amp[2])return 0;
        return amp[regNo];
    }
    if(live()){
        if(regNo==0x10)return clears?0x56:0x57;
        if(regNo==0x11)return 0x8044;
        if(regNo==0x13)return 0x810f;
        if(regNo==0x14)return 0x49;
    }
    if(regNo==0){
        if(is("b0_lost")&&irqs>=lead+2)return amp[0]&~8;
        if(is("silent_b0_late")&&irqs>=lead+8)return amp[0]|8;
        if(is("silent_b0_reassert")&&clears&&reads>=4)return amp[0]|8;
        if((is("b0_lag")||is("b0_lag_switch"))&&reads==1)return 0x4201;
        if(is("b0_bad_ctl"))return amp[0]^0x200;
        if(is("b0_dca")||is("b0_dca_nak"))return amp[0]|16;
        if(is("b0_both"))return amp[0]|1;
        if(is("dca")&&reads==1)return amp[0]|16;
        if(is("silent_ampe")&&reads==1)return amp[0]|8;
        if(delay||is("stale"))return amp[0]|1;
    }
    if(regNo==0x23&&is("silent_b0_sink"))return 1;
    if(regNo==0x23&&is("b0_sink"))return 0;
    if(regNo==1&&is("lost_conf"))return 0;
    if(regNo==0x10){
        if(is("alarm")||is("b0_alarm"))return 0x60;
        if(is("tdm")||is("b0_tdm"))return 0x440;
        if(is("no_clk"))return 0;
        if(is("lost_clk")||(is("sticky")&&reads==1))return 0x140;
        return 0x40;
    }
    if(regNo==0x11){
        if(pcm() && (!observedNZ||is("pcm_nosws")||is("pcm_glass")))return 0x8044;
        if(is("b0_switch"))return 0xa040;
        if(is("b0_amps"))return 0xc040;
        if((is("b0_lag")&&reads==1)||is("b0_noswitch")||is("silent_b0_off")||(is("b0_delay")&&irqs<=lead))return 0x8040;
        if(is("silent_b0_delay")&&reads<=5)return 0xe040;
        if(is("silent_b0_stuck"))return 0xe040;
        if(is("silent_switch")||(is("silent_late")&&irqs>=lead+2))return 0xe040;
        if(is("timeout")||is("refill_cancel")||is("refill_stall")||is("stale_token")||is("refill_addr")||is("pll")||(is("slow_pll")&&ms()-wakeAt<42))return 0x8000;
        if(is("no_ref"))return 0x40;
        if(is("lut"))return 0x8140;
        if(is("oor"))return 0x9040;
        if(is("lost_sws")&&irqs>=lead+2)return 0x8040;
        return unmuted&&!is("noengage")&&!(is("slow_sws")&&afterEnable<3)?0xe040:0x8040;
    }
    if(regNo==0x13){
        if(is("b0_mute"))return 0xc000;
        if(is("b0_no_oper"))return 0;
        if(is("wait"))return 0x1000;
        return (unmuted||is("silent_9"))&&!is("no_oper")?0x8000:0;
    }
    if(regNo==0x14){
        if(is("b0_bad_state"))return 7<<3;
        if(is("b0_bad_status"))return 0xffff;
        if(is("off"))return 0;
        if(is("alarm_state"))return 8<<3;
        if(delay||is("manager"))return 1<<3;
        return unmuted||is("silent_9")?9<<3:6<<3;
    }
    return amp[regNo];
}
static void traceI2c(unsigned pin,bool high){
    if(pin==48){
        if(clockHigh&&masterHigh!=high){
            if(high&&active)IODelay(extraUs); // synthetic cost per completed I2C transfer
            active=!high;
            bitno=byteNum=byteIn=0;reading=false;slaveHigh=true;
        }
        masterHigh=high;
    }else if(high!=clockHigh){
        clockHigh=high;
        if(!active)return;
        if(!clockHigh){slaveHigh=true;return;}
        bool slave=reading&&byteNum>0;
        // A failed SDA sample on the read-address ACK aborts before data.
        if(slave&&byteNum==1&&is("mmio_read")&&injected){
            assert(!bitno&&!masterHigh);return; // attempted STOP
        }
        if(slave&&byteNum==3){assert(!masterHigh);return;} // STOP
        if(bitno<8){
            if(slave){
                assert(masterHigh&&byteNum<=2);
                unsigned v=response();
                slaveHigh=(v>>((2-byteNum)*8+7-bitno))&1;
            }
            byteIn=byteIn*2+(masterHigh&&slaveHigh);
            ++bitno;
        }else{
            if(!slave){
                if(!byteNum){
                    talkEar=(byteIn&~1u)==0x68;
                    if(talkEar&&is("pcm_ear_gone")){slaveHigh=true;active=false;return;}
                }
                bool rd=!byteNum&&byteIn==0x6b;
                if(rd)assert(regNo<=4||regNo==0x10||regNo==0x11||regNo==0x13||regNo==0x14||
                             regNo==0x20||regNo==0x21||regNo==0x22||regNo==0x23||regNo==0x26);
                if(rd&&wakes&&!(amp[0]&1)){
                    ++activeReads[regNo];
                    if(!regNo){
                        ++reads;
                        if(is("race")&&reads==3)assertAmpe();
                        if(unmuted)++afterEnable;
                    }
                }
                if((is("silent_b0_write_nak")&&byteNum==3&&!regNo&&unmuted&&!injected)||
                   (rd&&wakes&&regNo==0x13&&!injected&&(is("b0_nak")||is("b0_dca_nak")))||
                   is("nack")||(is("late_nack")&&unmuted)||
                   (is("write_nak")&&byteNum==3&&regNo==0&&!(byteIn&1))||
                   (rd&&wakes&&(((is("wake_nak")||is("silent_wake_nak"))&&!regNo&&!injected)||
                   (is("status_nak")&&regNo==0x10&&!injected)||is("all_nak")))){
                    ++injected;slaveHigh=true;active=false;return;
                }
                slaveHigh=false;
            }else assert(masterHigh==(byteNum==2));
            if(!byteNum){
                assert(byteIn==0x6a||byteIn==0x6b||(pcm()&&(byteIn==0x68||byteIn==0x69)));
                assert(!latch[talkEar?1:89]); // out of reset
                reading=byteIn&1;
            }else if(!slave){
                if(byteNum==1)regNo=byteIn;
                if(byteNum==2)highByte=byteIn;
                if(byteNum==3){
                    assert(regNo<=4||regNo==0x20||regNo==0x21||regNo==0x22||regNo==0x23||regNo==0x26);
                    assert(regNo!=3);
                    if(talkEar){
                        ear[regNo]=highByte*256+byteIn;++earWrites;
                        if(!regNo){
                            assert(!(ear[0]&0x12)&&(ear[0]&0x4200)==0x4200);
                            if(!(ear[0]&1)&&!(ear[0]&8)&&!earWakes){
                                assert(ear[0x26]==0&&ear[0x23]==1&&ear[2]==0x18&&(ear[1]&7)==4&&irqs>=1&&irqs<24);
                                ++earWakes;ear[0]|=8;
                            }
                        }
                    }else{
                    amp[regNo]=highByte*256+byteIn;++writes;
                    if(!regNo){
                        assert(!(amp[0]&0x12)&&(amp[0]&0x4200)==0x4200);
                        const bool waking=!(amp[0]&1)&&!wakes;
                        if(!(amp[0]&1)&&!wakes){
                            assert(irqs>=1&&irqs<(pcm()?24:lead)&&(amp[1]&7)==4&&amp[0]==0x4200);
                            ++wakes;wakeAt=ms();
                        }
                        if(unmuted&&!(amp[0]&8))++clears;
                        unmuted=amp[0]&8;
                        if(unmuted){
                            assert(++engages==1&&irqs>=1&&irqs<(pcm()?24:lead)&&reads>=3);
                            assert(ms()-wakeAt<(lead-1)*40);
                            assert(!silent()&&amp[0]==0x4208&&amp[0x26]==1&&amp[0x20]==0x2003);
                            assert(amp[2]==0x18&&amp[0x23]==1&&(amp[1]&7)==4);
                            sawAmp=true;
                        }else ++mutes;
                        if(waking){
                            assert(amp[0x23]==unsigned(!silent()));
                            if(b0()||is("pcm_glass")||is("pcm_glass_switch"))assertAmpe();
                        }
                        if(is("silent_b0_ignore")&&clears==1&&!unmuted)assertAmpe();
                    }
                    }
                }
            }
            byteIn=bitno=0;++byteNum;
        }
    }
}
static unsigned pinOf(uintptr_t a){
    unsigned p=(a-addr(0))/4096;
    assert(p==1||p==48||p==49||p==89||(p>=121&&p<=124));
    assert((a&4095)==0||(a&4095)==4);return p;
}
static int pong_gpu_ld32(uintptr_t a,unsigned *v){
    unsigned p=pinOf(a);
    if((is("mmio")||(is("mmio_read")&&reads))&&wakes&&!injected&&p==48&&(a&4)){++injected;return 1;}
    if(!(a&4))*v=cfg[p];
    else *v=latch[p]|(p==48?(masterHigh&&slaveHigh):p==49?(clockHigh&&!is("stuck")):0);
    return 0;
}
static int pong_gpu_st32(uintptr_t a,unsigned v){
    unsigned p=pinOf(a);
    if(a&4){if(p==89&&v==2&&wakes)resetAt=ms();if(p==48||p==49)assert(!v);latch[p]=v;}
    else{
        cfg[p]=v;
        if(p==48||p==49)traceI2c(p,!(v&512));
    }
    return 0;
}
static QcomGlink link,peer;
static bool pump();
#include "PongPCM.h"
static PongPCM fifo;

struct Mapped {
    void *getBytesNoCopy(){return &fifo;}
    void release(){}
};
namespace Endpoint {
unsigned awake=1,available=1,clients=1,opens,starts,stops,maps,epoch=1,playing,origin,stopAt;
static Mapped mem;
static Mapped *acquire(unsigned &gen){gen=epoch;return &mem;}
static void offline(){available=0;}
}
static bool pcm(){return scenario.find("pcm")!=string::npos;}
static unsigned maximum,previousToken,batt;
static void produce(unsigned n){
    for(unsigned i=0;i<n;i++){
        int32_t v=(fifo.put%48<24)?INT32_MAX:INT32_MIN;
        fifo.mono[(fifo.put++)%PongFrames]=v;
    }
    assert(fifo.put-fifo.take<=PongFrames);
    Endpoint::stopAt=fifo.put;
}
static bool batteryTick(){++batt;return true;}
// macOS as the new plug-in shows it: the clock begins when the amplifiers are on, 512 frames are written 1536 ahead of their time,
// each with the mark. In the sound there is a click every 0.1 s; when it is heard tells whether the schedule is kept.
static bool hal(){return scenario.rfind("pcm_hal",0)==0;}
static struct {uint64_t origin;unsigned at,frames,holes;bool begun,over;} writer;
static std::vector<uint64_t> clicks;
static uint64_t soundsAt,lastClick;
static unsigned earMaximum,earOnly,earLoud,bottomLoud;
static void heardAt(int32_t top,int32_t low,uint64_t when){
    if(!hal())return;
    if(std::abs(top)>100000000)++earLoud;
    if(std::abs(low)>100000000)++bottomLoud;
    if(std::max(std::abs(top),std::abs(low))>100000000&&when>lastClick+50000){clicks.push_back(when);lastClick=when;}
}
static void halWrites(){
    if(!hal()||!Endpoint::playing||writer.over)return;
    if(!writer.begun){
        if(!fifo.engaged)return;
        writer.begun=true;writer.origin=ticks;fifo.markSeq=0;
    }
    if(ticks/1000%97==0&&is("pcm_hal_jitter"))return;
    while(writer.at<48000*8){
        uint64_t due=writer.origin+uint64_t(writer.at)*1000/48,early=1536*1000/48,late=0;
        if(is("pcm_hal_jitter"))late=writer.at*7919u%19000;
        if(is("pcm_hal_late")&&writer.at>=96256&&writer.at<96256+4096)late=100000; // once: a tenth of a second behind
        if(ticks+early<due+late)return;
        if(is("pcm_hal_gap")&&writer.at==96256){writer.at+=9600;continue;}         // macOS leaves out 0.2 s
        pongSetMark(&fifo,fifo.put,writer.origin+uint64_t(writer.at)*1000/48);
        for(unsigned i=0;i<512;++i,++writer.at){
            int32_t v=writer.at%4800<4?INT32_MAX/2:is("pcm_hal_slow")?0:(writer.at%96<48?1:-1)*400000; // never silent
            fifo.mono[(fifo.put+i)%PongFrames]=v;
            fifo.side[(fifo.put+i)%PongFrames]=is("pcm_hal_left")||is("pcm_hal_right")?v:0;
        }
        fifo.put+=512;
        assert(fifo.put-fifo.take<=PongFrames);
    }
    writer.over=true;Endpoint::stopAt=fifo.put;Endpoint::playing=0;
}
static bool pong_pcm_take(){return true;}
static void pong_pcm_drop(){}
namespace DbgLink {static void receive(const uint8_t *,unsigned){}}
namespace Bridge {static bool preroll(){return true;}}
static unsigned slave=6;
static std::vector<string> records;
extern "C" bool pong_run_record(const char *p,size_t n){
    assert(n==strlen(p) && n<=960 && n && p[n-1]=='\n');
    if(is("pcm_record_drop"))return false;
    records.emplace_back(p,n);return true;
}
#include "look.h"
#include "Audio.h"
#include "AudioExports.h"
struct Reply {uint64_t when;std::vector<uint8_t> data;};
static std::deque<Reply> pending;
static bool (*otherRings)();
static bool dspRings(){return (!pending.empty()&&pending.front().when<=ms())||(otherRings&&otherRings());}
static QcomGlinkChannel *remote,*battery,*batteryPeer;
static unsigned seen;
static void batteryPacket(void*,QcomGlinkChannel *c,const uint8_t *data,uint32_t n) {
    assert(c==battery&&n==4&&data[0]==0x78&&data[3]==0x12);++seen;
}
static unsigned sent,stops,closes,unmaps,releases,opens,prepared,starts;
static uint64_t playAt;
static unsigned le(const uint8_t *p){unsigned x;memcpy(&x,p,4);return x;}
static void incoming(void*,QcomGlinkChannel*,const uint8_t *p,uint32_t n){
    if(otherPeer&&otherPeer(p,n))return;
    assert(n>=24&&n<=512&&le(p)==(n<<8|0x60)&&le(p+4)==0x302);
    unsigned src=le(p+8),dst=le(p+12),tok=le(p+16),op=le(p+20);
    auto reply=[&](unsigned opcode,std::vector<unsigned> body,uint64_t when=0){
        unsigned len=24+unsigned(body.size())*4;
        unsigned h[]={len<<8|0x60,0x203,dst,src,tok,opcode};
        std::vector<uint8_t> raw(len);
        memcpy(raw.data(),h,24);
        memcpy(raw.data()+24,body.data(),body.size()*4);
        pending.push_back({when,raw});
    };
    if(op==AR_OP_GRAPH_STOP||op==AR_OP_GRAPH_CLOSE||op==AR_OP_MEM_UNMAP||op==AR_OP_PRM_RELEASE){
        assert(latch[89]==2 && latch[1]==2 && Audio::done==Audio::submitted && sent==Audio::done);
        assert(!Audio::lost&&!Audio::uncertain);
        if(op==AR_OP_GRAPH_STOP&&is("pcm_stop_timeout")){++stops;return;}
        if(op==AR_OP_GRAPH_CLOSE&&is("pcm_close_error")){++closes;reply(GPR_OP_BASIC_RESULT,{op,3});return;}
        if(op==AR_OP_MEM_UNMAP&&is("pcm_unmap_timeout")){++unmaps;return;}
    }
    assert(src==0x2001||src==2||src==1);
    if(op==GPR_OP_APM_GET_SPF_STATE){
        assert(n==40&&dst==1&&src==1&&!le(p+36));
        if(is("wrong_peer"))dst=2;
        reply(GPR_OP_APM_SPF_STATE,{is("notready")?0u:1u});return;
    }
    if(op==AR_OP_PRM_REQUEST||op==AR_OP_PRM_RELEASE){
        assert(src==2&&dst==2&&le(p+40)==2&&le(p+44)==0x800102c&&le(p+56)==1&&le(p+60)==0x104);
        if(op==AR_OP_PRM_REQUEST){
            assert(n==76&&le(p+64)==3072000&&le(p+68)==1&&le(p+72)==0);
            reply(AR_OP_PRM_REQUEST_DONE,{op,is("bad_clock")?1u:0u});
        }else{assert(n==64);++releases;reply(AR_OP_PRM_RELEASE_DONE,{op,0});}
        return;
    }
    if(op==AR_OP_WRITE){
        if(sent==1){
            assert(batteryPeer->up&&battery->up);
            unsigned sample=0x12345678;
            assert(!qcom_glink_send(&peer,batteryPeer,&sample,4));
        }
        assert(n==68&&dst==0x6001&&(pcm()||sent<lead+12)&&starts==2);
        const unsigned slice=pcm()?7680:15360,physical=pcm()?sent%32:sent<lead?sent%4:4+sent-lead;
        assert(tok==(pcm()?0x40000000+previousToken+sent:0x40000000+sent)&&le(p+24)==0x90004000+physical*slice&&le(p+28)==1);
        assert(le(p+32)==123&&le(p+36)==slice);
        assert(sent-Audio::done<4);
        if(sent>=4&&sent<lead)assert(Audio::done>sent-4);
        if(pcm()){
            bool audio=false,heardEar=false;
            soundsAt=std::max(soundsAt,ticks);
            for(unsigned i=0;i<960;i++){
                unsigned off=physical*slice+i*8;
                auto a=(int32_t*)(pages[1+off/16384].data+(off%16384));
                for(unsigned c=0;c<2;++c)assert(a[c]>=-Audio::PCM::Cap && a[c]<=Audio::PCM::Cap);
                assert(!a[0]||(earWakes&&Audio::Speaker::both&&!latch[1]));
                maximum=std::max(maximum,unsigned(std::abs(a[1])));
                earMaximum=std::max(earMaximum,unsigned(std::abs(a[0])));
                audio|=a[1]!=0;heardEar|=a[0]!=0;
                heardAt(a[0],a[1],soundsAt+i*1000/48);
            }
            soundsAt+=20000;
            earOnly+=!audio&&heardEar;
            if(audio){assert(unmuted&&activeReads[0x14]>=2);observedNZ++;}
            if(sent==40&&(is("pcm_missing")||is("pcm_late")||is("pcm_ssr")||is("pcm_dup"))){
                pong_audio_command(0);
                if(is("pcm_missing")){++sent;return;}
            }
            if(is("pcm_broken")&&sent==45)tok-=16;
            if(is("pcm_stall")&&sent>=20){++sent;return;}
            if(is("pcm_sleep")&&sent==40)Endpoint::awake=0;
            if(is("pcm_console")&&sent==40&&!previousToken)console=false;     // in the first sound only
            if(is("pcm_denied")&&sent==40)denied=true;
            if(is("pcm_death")&&sent==40)++Endpoint::epoch;
            if(is("pcm_cancel")&&sent==40)pong_audio_command(0);
            if(hal())Endpoint::playing=!writer.over;
            else if((is("pcm_long")||is("pcm_nosws"))&&sent<720)produce(960);
            else Endpoint::playing=0;
        }else if(sent>=lead){
            if(!silent())assert(unmuted&&afterEnable>=2);
            else assert(!unmuted&&!amp[0x23]);
            for(unsigned i:{0x10,0x11,0x13,0x14})assert(activeReads[i]>=2);
        }
        if(!sent)playAt=ms();
        ++sent;
        if(is("stall")||(is("refill_stall")&&sent>1))return;
        if(is("stale_token")&&sent==5)tok-=4; // right address, old token
        if(is("wrong_token"))++tok;
        if(is("wrong_src"))dst=0x6002;
        if(is("duplicate")&&sent==2)--tok;
        reply(AR_OP_WRITE_DONE,{le(p+24)+(is("refill_addr")&&sent==5?15360:0),is("bad_address")?0u:1u,is("bad_handle")?456u:123u,
              is("bad_status")?1u:0u,0,0,0,0},pcm()?soundsAt/1000+(is("pcm_late")&&sent==41?230:0):playAt+(is("drain")?1:is("late_drain")?2:40)*sent);
        if(is("pcm_dup")&&sent==41)pending.push_back(pending.back());
        return;
    }
    assert(dst==1||(op==AR_OP_SET_CFG&&dst==0x6001));
    if(op==AR_OP_MEM_MAP){
        assert(n==60&&le(p+24)==0x10003&&le(p+28)==0&&le(p+32)==0x90004000&&le(p+36)==1&&le(p+40)==245760);
        reply(GPR_OP_BASIC_RESULT,{op,0});
        if(!is("ack_only"))reply(AR_OP_MEM_MAP_DONE,{is("zero_handle")?0u:123u});
        return;
    }
    if(op==AR_OP_MEM_UNMAP){++unmaps;assert(le(p+24)==123);}
    else {
        assert(le(p+36)+40==n);
        if(op==AR_OP_GRAPH_OPEN){
            assert(le(p+60)==(opens?0x4001u:0x4006u));++opens;
            if(opens==2&&is("reject")){reply(GPR_OP_BASIC_RESULT,{op,1});return;}
        }else if(op==AR_OP_GRAPH_CLOSE)++closes;
        else if(op==AR_OP_GRAPH_STOP){
            printf("STOP sent=%u done=%u\n",sent,Audio::done);++stops;
        }
        else if(op==AR_OP_GRAPH_PREPARE)++prepared;
        else if(op==AR_OP_GRAPH_START){assert(prepared==2);++starts;}
        else if(op==AR_OP_SET_CFG){
            if(le(p+40)==0x6061)assert(le(p+56)==0&&le(p+60)==2&&le(p+64)==0x10002);
        }else assert(false);
    }
    reply(GPR_OP_BASIC_RESULT,{op,0});
}
static bool pump(){
    if(is("cancel")&&sent>=6&&!Audio::cleanup)pong_audio_command(0);
    if(is("refill_cancel")&&sent>=8&&!Audio::cleanup)pong_audio_command(0);
    if(is("late_progress")&&wakes&&!injected){IOSleep(260);++injected;}
    if(is("host_drain")&&wakes&&!injected){IOSleep(180);++injected;}
    if(is("slow_host")&&wakes&&!injected){IOSleep(83);++injected;}
    if(is("cancel_wait")&&wakes&&!Audio::cleanup)pong_audio_command(0);
    if(is("pcm_ssr")&&Audio::cleanup){slave=1;return false;}
    if(is("disconnect")&&sent>=6){Audio::channelState(nullptr,nullptr,0);return false;}
    assert(qcom_glink_poll(&link)>=0);
    assert(qcom_glink_poll(&peer)>=0);
    while(!pending.empty()&&pending.front().when<=ms()){
        auto &d=pending.front().data;
        int r=qcom_glink_send(&peer,remote,d.data(),unsigned(d.size()));
        if(r==QcomGlinkAgain)break;
        assert(r==0);pending.pop_front();
    }
    if(otherPump)otherPump();
    halWrites();
    if(is("pcm_hal_away")&&writer.at>96256&&!injected){++injected;IOSleep(300);}   // the worker is held up
    assert(qcom_glink_poll(&link)>=0);
    irqs=Audio::done;
    return true;
}
static void validate(){
    unsigned reads=0,peak=0;
    if(countPages==16){
        auto table=(uint64_t *)pages[0].data;
        for(unsigned i=0;i<2048;++i){
            if(i==2)assert(table[i]==pages[0].phys+4099);
            else if(i==512+128)assert(table[i]==pages[0].phys+8195);
            else if(i>=1028&&i<1088){
                unsigned leaf=i-1028;
                assert(table[i]==(pages[1+leaf/4].phys+4096*(leaf%4)+(3ull<<53)+0xfc3));
                ++reads;
            }else assert(!table[i]);
        }
        assert(reads==60);
        for(int i=0;i<30720;++i){
            auto pair=(int32_t*)pages[1+i/2048].data+2*(i%2048);
            assert(!pair[0]&&std::abs(pair[1])<=4194304);
            if(i<7680||i>=23040||silent())assert(!pair[1]);
            peak=std::max(peak,unsigned(std::abs(pair[1])));
            if(i>=8640&&i<22080&&!silent()&&i%48==12)assert(pair[1]==4194304);
        }
        assert(peak==(silent()?0u:4194304u));
    }
    assert(!held&&regs[0x800/4+109]==0x80001c01&&regs[0xc00/4+109]==8);
    if(Audio::Speaker::changed){
        assert(latch[1]==2&&latch[89]==2);
        if(!Audio::Dma::liveRoute)for(unsigned p:{48,49,121,122,123,124})assert(cfg[p]==0);
    }
#ifdef BASELINE
    assert(live()&&Audio::fault==22&&Audio::done==2&&pong_audio_value()==7);
    assert(!sawAmp&&Audio::clockWord==0x568044&&wakes==1&&clears==1&&!Audio::Dma::liveRoute);
    assert(activeReads[0x11]==2&&activeReads[0x14]==2);
    return;
#endif
    if(success()){
        assert(wakes==1&&engages==unsigned(!silent()&&!autoSets));
        if(b0()||is("race"))assert(autoSets==1&&clears==1&&!engages);
        for(unsigned i:{0x10,0x11,0x13,0x14})assert(activeReads[i]>=(silent()?4u:3u));
        assert(silent()?Audio::ampWord==0:Audio::ampWord==0xe040);
        if((is("wake_nak")||is("silent_wake_nak"))||is("status_nak"))assert(injected==1);
        assert(Audio::clockWord==(live()?0x568044:silent()?0x408040:0x40e040));
        assert(seen==1&&battery->up&&batteryPeer->up);
        assert(pong_audio_value()==5&&sent==lead+12&&Audio::done==sent&&sawAmp==bool(engages));
        assert(!unmuted&&stops==2&&closes==2&&unmaps==1&&releases==1&&!Audio::Dma::liveRoute);
    }else if(is("refill_cancel")){
        assert(pong_audio_value()==6&&sent>=8&&sent<=lead&&!sawAmp&&stops==2&&releases==1);
    }else if(is("cancel_wait")){
        assert(pong_audio_value()==6&&wakes&&!sawAmp&&stops==2&&releases==1);
    }else if(is("cancel")){
        assert(pong_audio_value()==6&&!unmuted&&sawAmp&&stops==2&&closes==2&&releases==1&&unmaps==1);
    }else {
        assert(pong_audio_value()==7);
        if(is("noengage")||is("b0_switch")||is("b0_amps")||is("b0_noswitch")){assert(Audio::fault==24&&clears==1);return;}
        if(is("late_qualify")){
            assert(Audio::fault==22&&sent==lead&&sawAmp&&!unmuted&&stops==2&&closes==2);
        }else if(is("late_progress")){
            assert(Audio::fault==20&&injected&&wakes&&!sawAmp&&sent<=lead);
        }else if(is("late_drain")){assert(sent==lead&&sawAmp&&!unmuted&&Audio::fault==21&&stops==2);}
        else if(is("stale_token")||is("refill_addr")||is("host_drain")||is("refill_stall")||is("drain")){
            assert(sent<=lead&&!sawAmp&&wakes);
            if(is("stale_token")||is("refill_addr")||is("refill_stall"))assert(!stops&&!closes&&!releases&&!unmaps&&Audio::Dma::liveRoute);
            else assert(stops==2&&closes==2);
            assert(Audio::fault==(is("refill_stall")?20u:(is("drain")||is("host_drain"))?21u:11u));
        }else if(is("b0_lost")||is("silent_b0_late")){
            assert(Audio::fault==23&&clears==1&&!engages);
            assert(irqs==sent && records[0].find(is("b0_lost")?"done=14 ":"done=20 ")!=string::npos);
        }else if(wakes&&!is("late_nack")&&!is("duplicate")&&!is("disconnect")&&!is("never_down")&&
           !is("lost_sws")&&!is("silent_late")){
            assert(sent>=4&&sent<=lead&&Audio::fault==22);
            assert(sawAmp==(is("noengage")||is("no_oper")));
            assert(resetAt>=wakeAt&&resetAt-wakeAt<630);
            if(is("timeout"))assert(sent==lead&&resetAt-wakeAt>=390&&activeReads[0x11]<16);
        }
        if(b0()){
            assert(!sawAmp&&autoSets);
            if(is("b0_bad_ctl"))assert(!clears&&Audio::Dma::liveRoute);
            else assert(clears);
            if(scenario.find("nak")==string::npos){
                for(unsigned i:{0x10,0x11,0x13,0x14})assert(activeReads[i]);
            }else assert(injected==1);
        }
        if(is("write_nak"))assert(injected==1&&!wakes&&!sawAmp&&sent<=lead&&Audio::fault==22);
        if(is("stale"))assert(amp[0]==0x4201&&!Audio::Dma::liveRoute);
        if(is("mmio")||is("mmio_read")||is("all_nak")||is("never_down"))assert(Audio::Dma::liveRoute);
        if(is("silent_late"))assert(Audio::fault==23&&!sawAmp);
        if(is("lost_sws"))assert(Audio::fault==24&&sawAmp);
        if(is("drain"))assert(!sawAmp&&irqs>=4);
        if(is("refill_cancel")&&sent>=8&&!Audio::cleanup)pong_audio_command(0);
    if(is("late_progress")&&wakes&&!injected){IOSleep(260);++injected;}
    if(is("host_drain")&&wakes&&!injected){IOSleep(180);++injected;}
    if(is("slow_host"))assert(injected&&!sawAmp&&wakes==1);
        if(is("tdm")||is("pll")||is("bad_address")||is("bad_handle")||is("bad_status")||is("stall"))assert(!sawAmp);
        if(is("reject"))assert(closes==1&&releases==1&&!unmaps);
        if(is("wrong_src")||is("wrong_token"))assert(!sawAmp);
        if(is("duplicate"))assert(sawAmp&&mutes&&!unmuted);
        if(is("ack_only"))assert(!unmaps&&Audio::Dma::liveRoute&&!sawAmp);
        if(is("nack")||is("wrong_rev")||is("overlap")||is("foreign"))assert(!writes);
    }
}
#ifndef MIC_TEST
static void halCheck(){
    assert(Audio::state==5&&!Audio::fault&&!fifo.engaged&&fifo.put==fifo.take);
    // Every click is heard 80 ms after its time on macOS's clock.
    unsigned n=0,wrong=0,worst=0,lastWrong=0,lastOff=0;
    for(uint64_t t:clicks){
        const double f=(double(t)-double(writer.origin)-80000)*48/1000,k=std::round(f/4800)*4800;
        const unsigned off=unsigned(std::abs(f-k)*1000/48);
        worst=std::max(worst,off);lastOff=off;
        if(off>1500){++wrong;lastWrong=n;}
        ++n;
    }
    printf("HAL %u clicks, %u off by more than 1.5 ms (last: %u), worst %u us, at the end %u us, short %u, ear %u bottom %u\n",n,wrong,lastWrong,worst,lastOff,Audio::PCM::under,earLoud,bottomLoud);
    if(is("pcm_hal")||is("pcm_hal_left")||is("pcm_hal_right")||is("pcm_hal_jitter")||is("pcm_hal_slow"))assert(n==79&&!wrong&&!Audio::PCM::under);
    if(is("pcm_hal_gap"))assert(n==78&&!wrong);
    if(is("pcm_hal_late"))assert(n>=78&&wrong&&worst<100000&&lastOff<worst-45000&&Audio::PCM::under&&Audio::PCM::under<8);
    if(is("pcm_hal_away"))assert(injected&&n>=76&&wrong&&Audio::PCM::under);
    if(is("pcm_hal_left"))assert(earLoud&&!bottomLoud);
    else if(is("pcm_hal_right"))assert(!earLoud&&bottomLoud);
    else assert(earLoud==bottomLoud);
}
int main(int argc,char **argv){
    assert(argc==2);
    scenario=argv[1];s1();amp[0]=ear[0]=0x4201; amp[3]=is("wrong_rev")?0x1b72:0xb73;
    if(live())amp[1]=0x8000;
    if(live()||is("manual_trace")||is("b0_trace"))extraUs=3000;
    if(is("manual_long")||is("silent_b0_long")||is("timeout")||is("refill_cancel")||
       is("refill_stall")||is("refill_addr")||is("stale_token"))extraUs=8000;
    if(is("manual_edge"))extraUs=11000;
    if(is("late_qualify"))extraUs=12000;
    amp[0x23]=1;
    if(is("foreign"))cfg[48]=8;
    static uint32_t ah,at,bh,bt;
    static uint8_t a[16384],b[16384],st[20*512];
    QcomGlinkFifo x={&ah,&at,a,sizeof a},y={&bh,&bt,b,sizeof b};
    qcom_glink_init(&link,x,y,nullptr,nullptr);
    qcom_glink_init(&peer,y,x,nullptr,nullptr);
    const QcomGlinkClient battcb={nullptr,batteryPacket};
    static uint8_t batrx[4096],battx[4096];
    battery=qcom_glink_channel(&link,"PMIC_RTR_ADSP_APPS",1024,4,batrx,&battcb,nullptr,0);
    batteryPeer=qcom_glink_channel(&peer,"PMIC_RTR_ADSP_APPS",1024,4,battx,&battcb,nullptr,1);
    Audio::listen();
    const QcomGlinkClient cb={nullptr,incoming};
    remote=qcom_glink_channel(&peer,"adsp_apps",512,20,st,&cb,nullptr,silent());
    for(unsigned i=0;i<4;++i)pump();
    assert(!writes&&!opens&&!sawAmp&&pong_audio_value()==0);
    if(is("pcm_posttone")||is("pcm_foreign_bank")){
        string later=scenario;scenario="ok";
        assert(!pong_audio_command(1));
        Audio::service();
        assert(Audio::state==5&&sent==24&&Audio::done==sent&&Audio::completed==8&&Audio::Dma::parked);
        assert(!Audio::Dma::liveRoute&&Endpoint::clients==1&&countPages==16);
        records.clear();
        scenario=later;
        if(is("pcm_foreign_bank"))regs[0x1000/4+9]=0x777;
    }
    if(pcm()){
        // Silence should neither wake B0 nor allocate any DSP resources.
        Endpoint::playing=1;fifo.put=40000;Audio::dispatch();
        assert(fifo.take==40000);
        if(is("pcm_posttone")||is("pcm_foreign_bank"))assert(sent==24&&countPages==16);
        else assert(!writes&&!sent&&!countPages);
        if(is("pcm_bad")){
            fifo.put+=65537;
            Audio::dispatch();
            assert(!writes&&Audio::fault==50&&!Endpoint::available);puts("TEST reject overrun");return 0;
        }
        unsigned runs=is("pcm_repeat")?5u:1u;
        for(unsigned run=0;run<runs;run++){
            amp[0]=ear[0]=0x4201;earWakes=0;wakes=reads=afterEnable=clears=engages=observedNZ=maximum=irqs=autoSets=0;
            memset(activeReads,0,sizeof(activeReads));
            previousToken+=sent;
            sent=starts=closes=prepared=stops=releases=unmaps=opens=0;
            if(is("pcm_glass")||is("pcm_glass_switch")){
                assert(fread(&fifo,sizeof fifo,1,stdin)==1);
                assert(fifo.put==48000 && !fifo.take && fifo.levelMilli==500 && fifo.callbacks==100);
                Endpoint::stopAt=fifo.put;Audio::PCM::tail=fifo.take;
                extraUs=3600;
            }else if(hal()){
                fifo.timed=1;++Endpoint::starts;
                Audio::speakerTurn=is("pcm_hal_left")?270:is("pcm_hal_right")?90:0;
            }else produce(is("pcm_long")?9600:4321);
            Endpoint::playing=is("pcm_long")||hal();
            Audio::dispatch();
            printf("TEST %s run=%u state=%u sent=%u periods=%u peak=%u fault=%u done=%u time=%llu\n",
                argv[1],run,Audio::state,sent,observedNZ,maximum,Audio::fault,Audio::done,(unsigned long long)ms());
            assert(!held && latch[1]==2 && latch[89]==2);
            if(is("pcm_foreign_bank")){
                assert(Audio::state==7 && Audio::fault==33 && !Endpoint::available);
                assert(!sent && !starts && !releases && !unmaps && regs[0x1000/4+9]==0x777 && !regs[137*1024]);
                return 0;
            }
            assert(countPages==16 && !unmuted && batt>0);
            char line[768];pong_audio_detail(line,sizeof line);puts(line);
            assert(Audio::written==sent&&Audio::nonzero==observedNZ+earOnly&&Audio::peak==std::max(maximum,earMaximum));
            if(is("pcm_missing")||is("pcm_ssr")||is("pcm_broken")||is("pcm_stall")||is("pcm_dup")){
                assert(!stops&&!closes&&!releases&&!unmaps&&Audio::Dma::liveRoute);
                assert(!Endpoint::available&&Audio::state==7);
                if(is("pcm_missing"))assert(Audio::fault==27&&ms()<2500);
                if(is("pcm_dup"))assert(Audio::fault==11);
                if(is("pcm_ssr"))assert(Audio::fault==16);
                if(!is("pcm_broken")&&!is("pcm_stall"))return 0;
            }else{
                assert(Audio::completed==observedNZ+earOnly&&sent==Audio::done);
            }
            if(is("pcm_close_error")||is("pcm_unmap_timeout")||is("pcm_stop_timeout")){
                assert(!releases&&Audio::Dma::liveRoute&&Audio::state==7&&!Endpoint::available);
                assert(stops==(is("pcm_stop_timeout")?1u:2u));
                assert(closes==(is("pcm_close_error")?1u:is("pcm_unmap_timeout")?2u:0u));
                assert(unmaps==unsigned(is("pcm_unmap_timeout")));return 0;
            }
            if(is("pcm_late")){assert(Audio::state==6&&stops==2&&releases&&unmaps);return 0;}
            if(is("pcm_glass")){
                assert(observedNZ && maximum && Audio::fault==24 && !Audio::Dma::liveRoute);
                assert(stops==2&&unmaps&&releases&&Audio::state==7);return 0;
            }
            if(is("pcm_nosws")){assert(Audio::state==7&&Audio::fault==24&&!Endpoint::available);return 0;}
            if(is("pcm_broken")||is("pcm_stall")){
                assert(Audio::state==7 && !Endpoint::available && Audio::fault==(is("pcm_broken")?11:20));return 0;
            }
            if(is("pcm_denied")){assert(Audio::state==7 && Audio::fault && !Endpoint::available);return 0;}
            if(is("pcm_console")){
                // The USB console went away in the middle: silent without it, and sound again when it is back.
                assert(Audio::state==6 && !Audio::fault && !Audio::Dma::liveRoute && Endpoint::available);
                const unsigned before=sent;
                produce(4321);Audio::dispatch();
                assert(sent==before && Audio::state==6);
                console=true;previousToken+=sent;
                amp[0]=ear[0]=0x4201;earWakes=0;wakes=reads=afterEnable=clears=engages=observedNZ=maximum=irqs=autoSets=0;
                memset(activeReads,0,sizeof(activeReads));
                sent=starts=closes=prepared=stops=releases=unmaps=opens=0;
                Audio::dispatch();
                assert(sent && Audio::state==5 && !Audio::fault && !Audio::Dma::liveRoute && stops==2 && closes==2);
                return 0;
            }
            if(is("pcm_sleep")||is("pcm_death")||is("pcm_cancel")){
                assert(Audio::state==6 && !Audio::fault && !Audio::Dma::liveRoute);
                if(is("pcm_cancel"))assert(!Endpoint::available);
                return 0;
            }
            if(hal()){halCheck();return 0;}
            assert(Audio::state==5&&!Audio::fault);
            if(is("pcm_ear_gone")||is("pcm_ear_other")||is("pcm_ear_never")||is("pcm_ear_stops"))assert(!Audio::Speaker::both);
            else assert(Audio::Speaker::both&&earWakes==1&&(ear[0]&1)&&earMaximum==maximum);
            if(is("pcm_glass_switch"))assert(observedNZ>=24&&maximum>32768&&Audio::PCM::switched);
            else assert(maximum>4000000);
            assert(fifo.put==fifo.take&&observedNZ>1&&sent>=84);
            assert(!Audio::Dma::liveRoute && regs[0x1000/4+9]==0x1f300 && regs[0x1800/4+9]==1);
            assert(!regs[0x800/4+108] && regs[0xc00/4+108]==0x20000);
            assert(stops==2&&closes==2&&releases==1&&unmaps==1);
            assert(!Audio::PCM::under);
            assert(!regs[137*1024]&&!regs[137*1024+8]&&!regs[137*1024+9]&&!regs[137*1024+10]&&!regs[137*1024+11]);
            if(is("pcm_record_drop"))assert(Audio::recordDrops==21);
            else {
                assert(records.size()==21 && !Audio::recordDrops);
                for(unsigned i=0;i<21;i++){
                    unsigned step=0;assert(sscanf(records[i].c_str(),"A6 close=%u",&step)==1&&step==i/2+1);
                    assert(records[i].find((i==20||i%2)?" ok ":" begin ")!=string::npos);
                }
                records.clear();
            }
            if(is("pcm_long"))assert(observedNZ>=359 && sent>435);
        }
        return 0;
    }
    assert(pong_audio_command(3)==EINVAL&&pong_audio_command(silent()?2:1)==0);
    assert(pong_audio_command(1)==EBUSY);
    IOSleep(70); // request to worker dispatch
    Audio::service();
    char detail[768];pong_audio_detail(detail,sizeof detail);
    printf("TEST %s %s %llu ms\n",argv[1],detail,(unsigned long long)ms());
    assert(pong_audio_command(1)==(Audio::cancel?ENXIO:EBUSY));
    validate();Audio::offline();
}
#endif
