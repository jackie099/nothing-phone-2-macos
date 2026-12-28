// SPDX-License-Identifier: BSD-2-Clause-Patent
// A model of everything the microphones need, written from the Linux drivers and not from our own code: RPMh slots, the reset pin,
// LPASS pins and macros, the SoundWire master, the codec, and the capture side of the audio DSP with its page table walk.
// Whatever would reset or confuse the phone ends the test: LPASS without its votes, a register nobody listed, a codec without power.
#include "PongMic.h"
#include <map>
#include <functional>
#include <cstdlib>
#define MUST(x) do {if(!(x)){printf("MODEL %s:%d at %llu us: %s\n",__FILE__,__LINE__,(unsigned long long)ticks,#x);fflush(stdout);abort();}} while(0)

struct Fault {                  // what goes wrong, and when
    int refuse=-1,silent=-1;    // the n-th command to the DSP
    int abortAt=-1;             // the n-th register access
    int stopAt=-1;              // the n-th look at the desktop
    uint64_t dieAt=~0ull;       // us: the worker ends
    uint64_t closeAt=~0ull;     // us: the DSP closes the channel
    int badRead=-1,failedRead=-1,lostRead=-1,shortRead=-1;  // the n-th buffer: wrong token, an error, never comes back, half full
    int staleAnswer=-1;         // the n-th codec read has an old answer in front of it
    bool noCodec=false,noTcs=false,quietBroadcast=false,leaseTaken=false;
    int slow=0;                 // us more for every answer of the DSP
};
struct Model {
    Fault fault;
    uint64_t now(){return ticks;}
    unsigned accesses=0,looks=0,commands=0;
    bool workerDead=false,ignoreClean=false;
    // ---- RPMh ----
    std::map<uint32_t,uint32_t> db,rsc;
    uint32_t vote[2][3]={{1800,1,7},{0,0,0}};
    bool leased=false;
    uint64_t tcsDone[3]={0,0,0};
    static constexpr uint32_t Address[2]={0x41200,0x42300};
    Model(){
        auto name=[&](uint32_t at,const char *n){char t[8]={};memcpy(t,n,strlen(n));memcpy(&db[at],t,4);memcpy(&db[at+4],t+4,4);};
        db[0]=1;db[4]=0x0c0330db;
        db[8]=0<<16|3;db[12]=1u<<16;             // one ARC entry, then five VRM entries
        db[24]=24u<<16|4;db[28]=5u<<16;
        name(144,"mx.lvl");
        const char *n[]={"ldoa1","smpb10","smpb1","bobc1","bobc10"};
        const uint32_t a[]={0x40100,Address[0],0x41300,Address[1],0x42500};
        for(unsigned i=0;i<5;i++){name(168+24*i,n[i]);db[168+24*i+16]=a[i];}
        for(unsigned i=0;i<3;i++){rsc[0xd00+0x2a0*i+0x18]=1;rsc[0xd00+0x2a0*i+0x3c]=0x10100;}
        rsc[0xd00]=0x7;
    }
    uint32_t rscRead(uint32_t r){
        if(r==0)return 0x20700;
        for(unsigned i=0;i<3;i++)if(tcsDone[i]&&ticks>=tcsDone[i]){
            const uint32_t t=0xd00+0x2a0*i;
            tcsDone[i]=0;rsc[t+0x18]=1;rsc[t+0x3c]=0x10100;rsc[0xd04]|=1u<<i;
        }
        return rsc[r];
    }
    void rscWrite(uint32_t r,uint32_t v){
        MUST(leased);
        if(r==0xd08){rsc[0xd04]&=~v;return;}
        for(unsigned i=0;i<3;i++){
            const uint32_t t=0xd00+0x2a0*i;
            if(r!=t+0x14||!(v>>24&1))continue;
            const uint32_t op=rsc[t+0x30],at=rsc[t+0x34],data=rsc[t+0x38];
            MUST(rsc[t+0x1c]==1&&rsc[t+0x10]==1&&(v>>16&1));
            unsigned rail=~0u;
            for(unsigned k=0;k<2;k++)if((at&~15u)==Address[k])rail=k;
            MUST(rail<2&&(at&15)<=8);
            uint32_t &x=vote[rail][(at&15)/4];
            if(op==0x108)rsc[t+0x40]=x;
            else {
                MUST(op==0x10108);
                // No other voltage, and S10B is never taken away.
                if((at&15)==0)MUST(data==(rail?3008:1800));
                if((at&15)==4)MUST(data==1||(rail==1&&data==0));
                if((at&15)==8)MUST(rail==1&&data==6);
                x=data;
            }
            rsc[t+0x18]=0;rsc[t+0x3c]=0;
            if(!fault.noTcs)tcsDone[i]=ticks+40;
        }
        rsc[r]=v;
    }
    // ---- Reset pin and codec power ----
    uint32_t cfg=1,io=0;        // input, pulled down, as the boot loader leaves it
    uint64_t resetHigh=0;
    bool resetLevel(){return cfg>>9&1?io>>1&1:(cfg&3)==3;}
    void pin(){
        const bool high=resetLevel();
        if(high&&!resetHigh){MUST(vote[0][1]&&vote[1][1]);resetHigh=ticks;codecReset();}
        if(!high)resetHigh=0;
    }
    bool codecAwake(){return resetHigh&&ticks-resetHigh>=20000&&vote[0][1];}
    // ---- LPASS ----
    bool macro=false,dcodec=false,clk312=false,clk318=false,clk30c=false;
    std::map<uint32_t,uint32_t> lpi{{0,1},{0x1000,1},{0x2000,1},{0xe000,1},{0x9a000,0xaa00}},va{{0xc0,0x10},{0xc4,1},{0xc8,2},{0xcc,3}},tx;
    std::map<uint32_t,uint32_t> lpi0=lpi;
    bool fsgen(){return clk30c&&clk318&&va[0]&1&&(va[4]&3)==1&&va[0x80]&2&&va[8]&1&&!(va[8]&2);}
    bool txOn(){return clk312&&clk318&&tx[0]&1&&tx[4]&1&&tx[0x90]&1;}
    bool swrOn(){return txOn()&&fsgen()&&tx[8]&1&&!(tx[8]&2);}
    // ---- SoundWire ----
    std::map<uint32_t,uint32_t> swr;
    unsigned bank=0;
    uint64_t busSince=0;
    std::deque<std::pair<uint64_t,uint32_t>> answers;
    int codecReads=0;
    bool frames(){
        return swrOn()&&swr[4]==3&&swr[0x1044]==4&&swr[0x18]==1&&(swr[0x101c+0x40*bank]&0xff)==0x0f&&
            (lpi[0]&0x3ff)==4&&(lpi[0x1000]&0x3ff)==6&&(lpi[0x2000]&0x3ff)==6&&(lpi[0xe000]&0x3ff)==6;
    }
    bool attached(){return frames()&&swr[0x500]==1&&busSince&&ticks-busSince>3000&&codecAwake()&&!fault.noCodec;}
    std::map<uint32_t,uint32_t> chip;
    void codecReset(){
        chip.clear();
        chip[0x3401]=0x0d;chip[0x3402]=0x01;chip[0x34b0]=0x0a;chip[0x3127]=0xa8;chip[0x3022]=0x10;chip[0x3025]=0x10;chip[0x3026]=0x10;
        chip[0x3410]=0;chip[0x300e]=0x20;chip[0x300f]=0x20;chip[0x3011]=0x20;chip[0x3405]=0x11;
    }
    void swrWrite(uint32_t r,uint32_t v){
        swr[r]=v;
        if(r==4)busSince=v==3?ticks:0;
        if(r==0x208)swr[0x200]&=~v;
        if(r==0x308&&v==1)answers.clear();
        if(r!=0x300&&r!=0x304)return;
        const uint32_t reg=v&0xffff,id=v>>16&15,dev=v>>20&15,data=v>>24;
        MUST(attached());
        if(dev==15){
            MUST(r==0x300&&id==15&&(reg==0x60||reg==0x70)&&data==0x0f);
            const unsigned next=reg==0x70;
            MUST(next!=bank&&(swr[0x101c+0x40*next]&0xff)==0x0f);
            bank=next;
            if(!fault.quietBroadcast)swr[0x200]|=1u<<10;
            return;
        }
        MUST(dev==1&&id<15&&(reg<0x500||(reg>=0x3000&&reg<0x3500)));
        if(r==0x300){chip[reg]=data;return;}
        MUST(data==1);
        if(codecReads++==fault.staleAnswer)answers.push_back({ticks+200,0x5a|((id+7)%15)<<8});
        answers.push_back({ticks+200,chip[reg]|id<<8});
    }
    uint32_t swrRead(uint32_t r){
        switch(r){
        case 0:return 0x01070000;
        case 0x14:return frames();
        case 0x100:return 8u<<10|8u<<15|4u<<5;
        case 0x30c:{unsigned n=0;for(auto &a:answers)n+=a.first<=ticks;return n<<16;}
        case 0x318:{MUST(!answers.empty()&&answers.front().first<=ticks);auto a=answers.front();answers.pop_front();return a.second;}
        case 0x104c:return bank;
        case 0x1090:return attached()?4:0;
        case 0x538:return attached()?0x01170223:0;
        case 0x53c:return attached()?0xabcd000d:0;
        }
        return swr[r];
    }
    // ---- What each ADC hears: which wire reaches the TX macro, and is it on? ----
    int amplitude(){            // of a 1 kHz tone, 0 when any part of the chain is wrong
        if(!frames()||!codecAwake())return 0;
        auto field=[&](uint32_t r,unsigned hi,unsigned lo){return chip[r]>>lo&((2u<<(hi-lo))-1);};
        if(!field(0x3408,3,3)||!field(0x3408,4,4)||!field(0x3417,0,0)||field(0x3405,7,0)||field(0x3457,1,1)!=1||field(0x3457,0,0))return 0;
        if((chip[0x3103]&0xce)!=0xce||(chip[0x3001]&0xc0)!=0x80)return 0;
        auto bias=[&](uint32_t r){return field(r,7,6)==1&&field(r,5,0)==0x23;};
        auto adc=[&](unsigned n){
            const uint32_t mode=n<3?0x3410:0x3411,hpf=n<3?0x300f:0x3011;
            const unsigned lo=n&1?0:4,h=n&1?6:5;
            return field(mode,lo+3,lo)==3&&field(0x3409,3+n,3+n)&&!field(hpf,h,h);
        };
        const uint32_t kind=tx[0x104],mux=tx[0x100]&15;
        if(!(kind&1)||!mux)return 0;
        const unsigned port=(mux-1)/4+1,channel=(mux-1)%4;
        if(port>2)return 0;
        const uint32_t m=swr[0x1124+0x100*(port-1)+0x40*bank],lane=swr[0x1128+0x100*(port-1)+0x40*bank],s=0x100*port+0x10*bank;
        // Both ends must agree on the place in the frame, and this is the place that stock and Linux use.
        if((m&0xffffff)!=1||lane!=port||chip[s+0x22]!=1||chip[s+0x24]||chip[s+0x28]!=port)return 0;
        if(swr[0x112c+0x100*(port-1)]!=chip[0x100*port+3]||swr[0x1134+0x100*(port-1)+0x40*bank]!=0xf0)return 0;
        if((m>>24)!=chip[s+0x20]||!(m>>24&1u<<channel)||chip[0xe0+0x10*bank]!=1)return 0;
        int level=0;
        if(port==1&&channel==0&&adc(1)&&bias(0x3022))level=3277;                                                // AMIC1, -20 dB
        if(port==1&&channel==1&&adc(2)&&bias(0x3025)&&field(0x3127,7,7)==1&&!field(0x3127,4,4))level=1638;      // AMIC3, -26 dB
        if(port==2&&channel==1&&adc(4)&&bias(0x3026)&&!field(0x3127,5,5)&&!field(0x3127,3,3))level=819;         // AMIC5, -32 dB
        if(!txOn()||(tx[0x400]&0x3f)!=0x24||(tx[0x404]&0x66)!=0x40||(tx[0x418]&3)!=1)return 0;
        return level;
    }
    // ---- The DSP's capture side ----
    struct Packet {uint64_t when;std::vector<uint8_t> data;};
    std::vector<Packet> outbox;
    std::map<uint32_t,int> graph;               // 0x4007 device, 0x4003 stream: 1 open 2 prepared 3 running
    std::map<uint32_t,bool> configured;
    uint32_t mapped=0,nextHandle=0x77;
    struct Buffer {uint64_t address;uint32_t token,handle;};
    std::deque<Buffer> buffers;
    unsigned overruns=0,reads=0,filled=0;
    uint64_t runSince=0,periods=0;
    bool held(){return graph[0x4007]||graph[0x4003]||mapped;}
    // The way of the DSP's own address through the page table that AudioDma.h wrote, to memory of the host.
    uint8_t *walk(uint64_t dsp,bool write){
        using namespace Audio::Dma;
        MUST((dsp>>32)==1);
        const uint32_t va=uint32_t(dsp);
        const unsigned cb=Audio::Dma::bank;
        MUST(liveRoute&&regs[(0x800+4*slot)/4]==(0x80000000|Sid)&&regs[(0xc00+4*slot)/4]==cb&&regs[context(cb)/4]&1);
        auto t=(uint64_t *)pages[0].data;
        const uint64_t l1=t[va>>30],l2=t[512+(va>>21&511)],l3=t[1024+(va>>12&511)];
        MUST(l1==(pages[0].phys+4096|3)&&l2==(pages[0].phys+8192|3)&&(l3&3)==3&&(l3>>10&1));
        MUST((l3>>7&1)==!write);
        for(auto &p:pages)if(p.phys==(l3&0xffffffc000ull))return p.data+(l3&0x3000)+(va&0xfff);
        MUST(!"the page belongs to nobody");return nullptr;
    }
    void reply(uint32_t to,uint32_t from,uint32_t token,uint32_t op,std::vector<uint32_t> body,unsigned us=300){
        const uint32_t len=24+uint32_t(body.size())*4,h[]={len<<8|0x60,0x203,from,to,token,op};
        std::vector<uint8_t> raw(len);
        memcpy(raw.data(),h,24);memcpy(raw.data()+24,body.data(),body.size()*4);
        outbox.push_back({ticks+us+unsigned(fault.slow),raw});
    }
    bool incoming(const uint8_t *p,uint32_t n){
        const uint32_t src=le(p+8),dst=le(p+12),token=le(p+16),op=le(p+20);
        if(!(src==MIC_PORT||((src==1||src==2)&&token>>28==2)))return false;
        MUST(!workerDead);
        if(op==AR_OP_READ){
            MUST(n==56&&dst==0x6024&&graph[0x4003]==3&&le(p+32)==mapped&&mapped&&le(p+36)==960);
            const uint64_t a=le(p+24)|uint64_t(le(p+28))<<32;
            MUST(a>=0x190100000ull&&a+960<=0x190104000ull);
            for(auto &b:buffers)MUST(a+960<=b.address||a>=b.address+960);
            MUST(buffers.size()<16);
            buffers.push_back({a,token,le(p+32)});
            return true;
        }
        const int k=int(commands++);
        if(k==fault.silent)return true;
        const bool refuse=k==fault.refuse;
        auto basic=[&]{reply(src,dst,token,GPR_OP_BASIC_RESULT,{op,refuse?1u:0u});};
        if(op==GPR_OP_APM_GET_SPF_STATE){MUST(src==1&&dst==1&&n==40);reply(src,dst,token,GPR_OP_APM_SPF_STATE,{refuse?0u:1u});return true;}
        if(op==AR_OP_PRM_REQUEST||op==AR_OP_PRM_RELEASE){
            const bool on=op==AR_OP_PRM_REQUEST;
            MUST(src==2&&dst==2);
            const uint32_t what=le(p+44),id=what==0x08001032?le(p+56):le(p+60);
            if(!refuse){
                if(what==0x08001032){
                    MUST(id==1||id==2);
                    if(!on&&fault.refuse<0)MUST(!clk312&&!clk318&&!clk30c);
                    (id==1?macro:dcodec)=on;
                }else {
                    MUST(what==0x0800102c&&le(p+56)==1&&(id==0x312||id==0x318||id==0x30c)&&macro&&dcodec);
                    if(on)MUST(le(p+64)==19200000&&le(p+68)==1&&le(p+72)==0);
                    if(!on)MUST(graph[0x4007]!=3);
                    (id==0x312?clk312:id==0x318?clk318:clk30c)=on;
                }
            }
            reply(src,dst,token,on?AR_OP_PRM_REQUEST_DONE:AR_OP_PRM_RELEASE_DONE,{op,refuse?1u:0u});
            return true;
        }
        MUST(src==MIC_PORT&&dst==1);
        if(op==AR_OP_MEM_MAP){
            MUST(le(p+32)==0x90100000&&le(p+36)==1&&le(p+40)==16384&&!mapped);
            walk(0x190100000ull,true);walk(0x190103000ull,true);
            if(refuse){basic();return true;}
            basic();
            mapped=nextHandle++;
            reply(src,dst,token,AR_OP_MEM_MAP_DONE,{mapped},900);
            return true;
        }
        if(op==AR_OP_MEM_UNMAP){MUST(le(p+24)==mapped&&!graph[0x4003]);if(!refuse)mapped=0;basic();return true;}
        if(op==AR_OP_GRAPH_OPEN){
            const uint32_t sg=le(p+60);
            MUST((sg==0x4007||sg==0x4003)&&!graph[sg]&&(sg==0x4007||graph[0x4007]));
            if(!refuse)graph[sg]=1;
            basic();return true;
        }
        if(op==AR_OP_SET_CFG){
            const uint32_t iid=le(p+40);
            const uint32_t sg=iid==0x6070?0x4007:0x4003;
            MUST((iid==0x6070||(iid>=0x6022&&iid<=0x6024))&&graph[sg]==1);
            if(!refuse)configured[sg]=true;
            basic();return true;
        }
        const uint32_t sg=le(p+60);
        MUST((sg==0x4007||sg==0x4003)&&le(p+56)==1);
        int &g=graph[sg];
        const int other=graph[sg==0x4007?0x4003:0x4007];
        if(op==AR_OP_GRAPH_PREPARE){MUST(g==1&&configured[sg]);if(!refuse)g=2;}
        else if(op==AR_OP_GRAPH_START){
            MUST(g==2&&(sg==0x4007||other==3)&&clk312&&clk318&&clk30c);
            if(!refuse){g=3;if(sg==0x4003){runSince=ticks;periods=0;}}
        }else if(op==AR_OP_GRAPH_STOP){
            MUST(g==3&&(sg==0x4003||other!=3));
            if(!refuse)g=1;
        }else if(op==AR_OP_GRAPH_CLOSE){
            MUST(g&&g!=3&&(sg==0x4003||!graph[0x4003]));
            if(!refuse){g=0;configured[sg]=false;if(sg==0x4003)buffers.clear();}
        }else MUST(!"unknown command");
        basic();
        return true;
    }
    bool rings(){
        if(graph[0x4003]==3&&graph[0x4007]==3&&!buffers.empty()&&ticks>=runSince+(periods+1)*10000)return true;
        for(auto &o:outbox)if(o.when<=ticks)return true;
        return ticks>=fault.closeAt;
    }
    void pump(){
        // Sound: 10 ms at a time while both graphs run.
        while(graph[0x4003]==3&&graph[0x4007]==3&&ticks>=runSince+(periods+1)*10000){
            const uint64_t frame=periods++*480;
            const int level=amplitude();
            if(buffers.empty()){overruns++;continue;}
            const Buffer b=buffers.front();buffers.pop_front();
            const int k=int(reads++);
            auto out=(int16_t *)walk(b.address,true);
            walk(b.address+959,true);
            static const int q[]={0,4277,8481,12539,16384,19947,23170,25997,28378,30274,31650,32488,32768};
            for(unsigned i=0;i<480;i++){
                const unsigned at=(frame+i)%48,ph=at%24;
                const int v=q[ph>12?24-ph:ph];
                out[i]=int16_t((at>=24?-v:v)*int64_t(level)/32768);
            }
            if(level)filled++;
            else if(filled)out[0]=1;                // a real converter is never quite silent, also on its way down
            if(k==fault.lostRead)continue;
            // As the phone's DSP answers: 14 words, the time in us right after the size, and 2 ms in the first buffer after a start.
            const uint32_t bytes=k==fault.failedRead?0u:k==fault.shortRead?480u:periods==1?192u:960u;
            reply(MIC_PORT,0x6024,b.token+(k==fault.badRead?1:0),AR_OP_READ_DONE,
                {k==fault.failedRead?1u:0u,uint32_t(b.address),uint32_t(b.address>>32),b.handle,bytes,uint32_t(ticks),uint32_t(ticks>>32),
                 0x80000000u,bytes/96,0,0,0,0,0},200);
        }
        if(ticks>=fault.closeAt&&remote&&remote->up){
            fault.closeAt=~0ull;
            Audio::channelState(nullptr,Audio::channel,0);
        }
        for(size_t i=0;i<outbox.size();){
            if(outbox[i].when>ticks){i++;continue;}
            const int r=qcom_glink_send(&peer,remote,outbox[i].data.data(),unsigned(outbox[i].data.size()));
            if(r==QcomGlinkAgain)break;
            MUST(!r);
            outbox.erase(outbox.begin()+long(i));
        }
    }
    // ---- The one door to all registers ----
    bool aborted=false;
    int access(unsigned w,uint32_t r,uint32_t *v,bool write){
        MUST(mic_allowed(w,r,write)&&!(aborted&&w>=MicLpi));
        const uint32_t pa=mic_base[w]+r;
        MUST(!(pa>=0x0f11c000&&pa<0x0f120000)&&!(pa>=0x0f124000&&pa<0x0f128000));
        if(int(accesses++)==fault.abortAt){if(w>=MicLpi)aborted=true;return 1;}
        if(w>=MicLpi){
            MUST(macro&&dcodec&&!workerDead);
            if(w==MicVa)MUST(clk30c&&clk318);
            if(w==MicTx)MUST(clk312&&clk318);
            if(w==MicSwr)MUST(swrOn());
        }
        switch(w){
        case MicDb:MUST(!write);*v=db.count(r)?db[r]:0;break;
        case MicRsc:if(write)rscWrite(r,*v);else *v=rscRead(r);break;
        case MicTlmm:
            if(write){(r==0x2b000?cfg:io)=*v;pin();}
            else *v=r==0x2b000?cfg:(io&~1u)|resetLevel();
            break;
        case MicLpi:if(write)lpi[r]=*v;else *v=lpi[r];break;
        case MicVa:if(write)va[r]=*v;else *v=va[r];break;
        case MicTx:if(write)tx[r]=*v;else *v=tx[r];break;
        case MicSwr:if(write)swrWrite(r,*v);else *v=swrRead(r);break;
        }
        return 0;
    }
    // ---- Everything as before? ----
    bool powered(){return resetLevel()||vote[1][1];}
    bool lpassBack(){
        return !macro&&!dcodec&&!clk312&&!clk318&&!clk30c&&lpi==lpi0&&!(tx[0]&1)&&!(tx[4]&1)&&!(tx[8]&1)&&!(tx[0x400]&0x20)&&
            !(va[0]&1)&&!(va[4]&1)&&!(va[8]&1)&&!(va[0x80]&2)&&swr[4]!=3;
    }
    bool clean(){return !powered()&&lpassBack()&&!held()&&!(Audio::Dma::users&Audio::Dma::ForMic)&&!leased&&!::held;}
};
