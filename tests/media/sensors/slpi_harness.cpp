// The real Slpi.cpp and SlpiControl.c against a simulated SLPI, AOP, RPMh and SMMU, with the real firmware file as data.
#include "kernel_mock.h"
#define FIRMWARE(name) (std::string(getenv("FIRMWARE"))+"/" name).c_str()
#include "SlpiRing.h"
#include "SlpiShim.h"
#include "QcomGlink.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
// The remote side runs the same transport under its original names.
extern "C" {
#define HOST(x) decltype(slpi_##x) host_##x __asm__("_qcom_" #x)
HOST(smem_partition); HOST(smem_find); HOST(smem_alloc); HOST(smp2p_init_out); HOST(smp2p_add_entry); HOST(smp2p_update);
HOST(glink_init); HOST(glink_channel); HOST(glink_poll); HOST(glink_send);
}
static std::string scenario;
static bool is(const char *s) {return scenario==s;}
alignas(16384) static uint8_t shared_[0x200000+16384],memory_[0x1900000],db_[0x20000+16384],tcs_[0x10000],bell_[16384],lock_[16384],mail_[16384],smmu_[0x100000];
static uint32_t *shared=(uint32_t *)shared_,*mail=(uint32_t *)mail_,*tcs=(uint32_t *)tcs_,*smmuReg=(uint32_t *)smmu_;
static uint32_t *db=(uint32_t *)(db_);
extern "C" {
unsigned long gPhysBase=0x801004000,gPhysSize=0x280000000;
boolean_t pmap_valid_page(ppnum_t p) {return ram.count(uint64_t(p)<<14)!=0;}
int get_system_inshutdown() {return 0;}
unsigned pong_gpu_state() {return 5;} unsigned pong_touch_state() {return 208;} bool pong_usb_active() {return true;}
unsigned pong_adsp_current() {return is("noadsp") ? 4 : 5;}
static int leases,route;
bool pong_adsp_take_tcs() {assert(!leases++); return true;} void pong_adsp_drop_tcs() {assert(!--leases);}
bool pong_audio_route_lock() {assert(!route++); return true;} unsigned pong_audio_route_slot() {assert(route==1); return is("parked") ? 109 : 0;} void pong_audio_route_unlock() {assert(!--route);}
int pong_gpu_ld32(uintptr_t,uint32_t *); int pong_gpu_st32(uintptr_t,uint32_t); int pong_gpu_st8(uintptr_t,unsigned);
int pong_touch_ld32(uintptr_t,uint32_t *); int pong_touch_ld64(uintptr_t,uint64_t *); int pong_touch_st32(uintptr_t,uint32_t); int pong_touch_st64(uintptr_t,uint64_t);
int pong_pas12(unsigned,uint64_t,uint64_t);
}
static uintptr_t physical_window(uint64_t pa,size_t n) {
    struct {uint64_t pa; size_t n; uint8_t *p;} w[]={{0x80900000,0x200000,shared_},{0x1f40000,16384,lock_},{0xed18000,16384,bell_},{0xc300000,16384,mail_},
        {0x80860000,0x20000,db_},{0x17a20000,0x10000,tcs_},{0x88000000,0x1900000,memory_},{0x15000000,0x100000,smmu_}};
    for (auto &x:w) if (x.pa==pa && x.n==n) return (uintptr_t)x.p;
    fprintf(stderr,"unexpected physical map %llx+%zx\n",(unsigned long long)pa,n); abort();
}
#include "PongIpcc.h"                                    // no interrupt here: the worker looks in its old rhythm
extern "C" {
void pong_ipcc_open(unsigned) {} unsigned pong_ipcc_seen(unsigned) {return 0;} void pong_ipcc_ring(unsigned) {}
void pong_ipcc_rest(unsigned peer,unsigned,bool,unsigned poll,unsigned) {assert(peer==PongIpccSlpi); IOSleep(poll);}
void pong_ipcc_counts(unsigned,pong_ipcc_count *out) {*out={};}
}
#include "worker.inc"
#define prepare control_prepare
extern "C" {
#include "control.inc"
}
#undef prepare

// --- the simulated side
static int pas; static uint64_t boot_ms; static unsigned bells;
static std::string aop; static unsigned rail[2]={3,4},peak[2]; static unsigned xoVote;
static QcomSmp2p dsp; static QcomGlink remote; static QcomGlinkChannel *router,*rpcch,*noise; static uint8_t rstore[16*2048];
static std::string got[2]; static unsigned resumed; static bool linkUp,ended;
static uint32_t rd32(const uint8_t *p) {uint32_t v; memcpy(&v,p,4); return v;}
static bool find_item(unsigned id,unsigned *at,unsigned *n) {
    QcomSmem m={(volatile uint8_t *)shared,0x200000}; QcomSmemPartition p; assert(!host_smem_partition(&m,3,0,&p));
    return !host_smem_find(&m,&p,id,at,n);
}
static uint32_t *make_item(unsigned id,unsigned n) {
    QcomSmem m={(volatile uint8_t *)shared,0x200000}; QcomSmemPartition p; unsigned at,len; assert(!host_smem_partition(&m,3,0,&p));
    int rc=host_smem_alloc(&m,&p,id,n); assert(!rc||rc==QcomSmemExists); assert(!host_smem_find(&m,&p,id,&at,&len)); return shared+at/4;
}
int pong_gpu_ld32(uintptr_t a,uint32_t *v) {
    assert(!(a&3)); __atomic_load((uint32_t *)a,v,__ATOMIC_SEQ_CST);
    return is("fault") && pas==3 && a>=(uintptr_t)shared_ && a<(uintptr_t)shared_+0x200000;
}
int pong_gpu_st8(uintptr_t a,unsigned v) {assert(a>=(uintptr_t)memory_||a>=(uintptr_t)shared_); *(uint8_t *)a=(uint8_t)v; return 0;}
int pong_gpu_st32(uintptr_t a,uint32_t v) {
    if (a==(uintptr_t)(lock_+0x3000) && is("busy")) return 0;
    *(uint32_t *)a=v;
    if (a==(uintptr_t)(bell_+0xc)) {
        assert(v==0||v==0x40000||v==0x40002); bells++;
        if (!v && !is("qmp")) {mail[10]=mail[9]; mail[5]=mail[12]=mail[11]; if (mail[32]) {assert(mail[32]==64); aop=(char *)(mail+33); mail[32]=0;}}
    }
    if (a==(uintptr_t)&tcs[0xd08/4]) tcs[0xd04/4]&=~v;
    for (int i=0;i<3;i++) {
        unsigned at=(0xd00+0x2a0*i)/4;
        if (a!=(uintptr_t)&tcs[at+5]||!(v&(1<<24))) continue;
        for (int j=0;j<2;j++) {
            unsigned k=at+12+5*j; assert((tcs[k+1]&~4u)==0x30020||tcs[k+1]==0x30028); assert(tcs[k]==0x108||tcs[k]==0x10108);
            if (tcs[k+1]==0x30028) {assert(j==1&&tcs[k]==0x10108); xoVote=tcs[k+2];}
            else {unsigned r=(tcs[k+1]-0x30020)/4; if (tcs[k]==0x108) tcs[k+4]=rail[r]; else {rail[r]=tcs[k+2]; if (rail[r]>peak[r]) peak[r]=rail[r];}}
            tcs[k+3]=0x10100;
        }
        tcs[0xd04/4]|=1u<<i;
    }
    return 0;
}
static uint32_t reg(unsigned o) {return smmuReg[o/4];}
int pong_touch_ld32(uintptr_t a,uint32_t *v) {assert(a>=(uintptr_t)smmu_&&a<(uintptr_t)smmu_+sizeof smmu_); *v=*(uint32_t *)a; return 0;}
int pong_touch_ld64(uintptr_t a,uint64_t *v) {assert(a>=(uintptr_t)smmu_&&a<(uintptr_t)smmu_+sizeof smmu_); *v=*(uint64_t *)a; return 0;}
static bool enabledBank() {return reg(136*4096)&1;}
int pong_touch_st32(uintptr_t a,uint32_t v) {
    unsigned o=unsigned(a-(uintptr_t)smmu_); assert(o<sizeof smmu_);
    assert(o==0x800+4*109||o==0xc00+4*109||o==0x1000+4*9||o==0x1800+4*9||o/4096==128+9);     // only the free slot 109 and bank 9
    if (o==0xc00+4*109) assert((reg((128+9)*4096)&1) && (v&255)==9);                         // bank live before the stream points at it
    if (o==0x800+4*109) assert(reg(0xc00+4*109)==9 && v==0x80000541);
    smmuReg[o/4]=v; return 0;
}
int pong_touch_st64(uintptr_t a,uint64_t v) {unsigned o=unsigned(a-(uintptr_t)smmu_); assert(o==(128+9)*4096+0x20||o==(128+9)*4096+0x28); *(uint64_t *)a=v; return 0;}
// A 36-bit, 4 KiB granule, three level walk as the SMMU does it.
static uint8_t *walk(uint32_t iova) {
    unsigned cb=(128+9)*4096; uint64_t t=*(uint64_t *)(smmu_+cb+0x20); assert(t>>48==0x541); t&=(1ull<<48)-1;
    auto entry=[](uint64_t table,unsigned i) {auto page=ram.find(table&~16383ull); assert(page!=ram.end()); return *(uint64_t *)(page->second+(table&16383)+8*i);};
    uint64_t l1=entry(t,iova>>30); if ((l1&3)!=3) return nullptr;
    uint64_t l2=entry(l1&0xffffff000ull,iova>>21&511); if ((l2&3)!=3) return nullptr;
    uint64_t l3=entry(l2&0xffffff000ull,iova>>12&511); if ((l3&3)!=3) return nullptr;
    assert((l3>>10&1)&&(l3>>6&3)==1&&(l3>>53&3)==3&&(l3>>8&3)==3&&((l3>>2&7)==0||(l3>>2&7)==1||(l3>>2&7)<8));
    uint64_t pa=(l3&0xffffff000ull)|(iova&4095); auto page=ram.find(pa&~16383ull); assert(page!=ram.end()); return page->second+(pa&16383);
}
int pong_pas12(unsigned cmd,uint64_t a,uint64_t b) {
    ++pas;
    if (pas==1) {
        assert(cmd==1&&!b&&ram.count(a)); auto f=fopen(FIRMWARE("slpi.mdt"),"rb"); assert(f);
        for (int i=0;i<5724;i++) assert(getc(f)==ram[a][i]); assert(getc(f)==EOF); fclose(f);
        assert(aop=="{class: image, res: load_state, name: slpi, val: on}" && rail[0]==8 && rail[1]==8 && xoVote==3);
        return is("init");
    }
    if (pas==2) {assert(cmd==2&&a==0x88000000&&b==0x1900000); return 0;}
    assert(cmd==5&&!a&&!b&&pas==3);
    auto f=fopen(FIRMWARE("slpi.mbn"),"rb"); assert(f); std::string fw(9085736,0); assert(fread(&fw[0],1,fw.size(),f)==fw.size()); fclose(f);
    unsigned ph=rd32((uint8_t *)&fw[28]); size_t covered=0;
    for (unsigned i=0;i<24;i++) {
        auto h=(uint8_t *)&fw[ph+32*i]; if (rd32(h)!=1||(rd32(h+24)>>24&7)==2) continue;
        unsigned off=rd32(h+4),pa=rd32(h+12),fs=rd32(h+16),mem=rd32(h+20); if (!mem) continue;
        assert(!memcmp(memory_+(pa-0x88000000),&fw[off],fs)); for (unsigned k=fs;k<mem;k++) assert(!memory_[pa-0x88000000+k]); covered+=mem;
    }
    printf("  %zu bytes of segments checked\n",covered); assert(covered>0x1000000);
    if (is("auth")) return 1;
    boot_ms=mach_absolute_time()/1000000; return 0;
}
static void remote_data(void *c,QcomGlinkChannel *,const uint8_t *p,uint32_t n) {
    unsigned i=(unsigned)(uintptr_t)c; got[i].append((const char *)p,n); got[i]+='|';
    std::string echo=std::string("echo:")+std::string((const char *)p,n<100?n:100);
    // Answers of every size stock allows, some in one piece, on the channel they came from.
    if (!host_glink_send(&remote,i?rpcch:router,echo.data(),(uint32_t)echo.size())) resumed++;
}
static void IOSleep(unsigned n) {
    usleep(n>5?5000:n*200);
    if (!boot_ms||ended) return;
    uint64_t t=mach_absolute_time()/1000000-boot_ms;
    static int stage=0; unsigned at,len;
    if (is("stuck")) return;
    if (stage==0 && t>=2) {dsp={}; host_smp2p_init_out(&dsp,make_item(481,340),3,0); assert(!host_smp2p_add_entry(&dsp,"slave-kernel")); dsp.in=nullptr; stage=1; return;}
    if (stage==1 && t>=5) {host_smp2p_update(&dsp,0,7,is("fatal")?1:2); stage=2;}
    if (stage==2 && t>=20) {host_smp2p_update(&dsp,0,4,4); stage=3;}
    if (stage<2) return;
    if (!linkUp && find_item(478,&at,&len) && find_item(479,&at,&len)) {
        find_item(478,&at,&len); assert(len==32); auto d=(volatile uint32_t *)shared+at/4;
        find_item(479,&at,&len); assert(len==16384); auto ours=(volatile uint8_t *)shared_+at; auto theirs=(volatile uint8_t *)make_item(480,16384);
        host_glink_init(&remote,{d+3,d+2,theirs,16384},{d+1,d,ours,16384},nullptr,nullptr);
        const QcomGlinkClient cb={nullptr,remote_data};
        router=host_glink_channel(&remote,"IPCRTR",2048,5,rstore,&cb,(void *)0,1);
        rpcch=host_glink_channel(&remote,"fastrpcglink-apps-dsp",512,8,rstore+5*2048,&cb,(void *)1,1);
        noise=host_glink_channel(&remote,"sysmon_slpi",0,0,nullptr,&cb,nullptr,1); linkUp=true;
    }
    if (linkUp) assert(host_glink_poll(&remote)>=0);
    if (is("dies") && slpi_current()==SlpiLive && !resumed) {
        QcomSmem m={(volatile uint8_t *)shared,0x200000}; QcomSmemPartition p; assert(!host_smem_partition(&m,0xfffe,0xfffe,&p));
        assert(!host_smem_alloc(&m,&p,424,40)&&!host_smem_find(&m,&p,424,&at,&len)); strcpy((char *)shared+at,"err: sns test"); host_smp2p_update(&dsp,0,1,1);
    }
    if (is("garbage") && slpi_current()==SlpiLive) {remote.tx.data[*remote.tx.head]=0xff; *remote.tx.head=(*remote.tx.head+8)%16384;}
}
static void fixture() {
    mail[0]=0x4d41494c; mail[1]=1; mail[3]=65535; mail[13]=128; mail[14]=128;
    auto toc=shared+(0x200000-4096)/4; toc[0]=0x434f5424; toc[1]=1; toc[2]=3;
    const uint32_t hosts[]={0x20000,0x30000,0xfffefffe};
    for (unsigned n=0;n<3;n++) {
        auto e=toc+8+12*n; e[0]=0x10000+0x40000*n; e[1]=0x40000; e[3]=hosts[n]; e[4]=64;
        auto h=shared+e[0]/4; h[0]=0x54525024; h[1]=e[3]; h[2]=h[4]=e[1]; h[3]=32;
    }
    if (is("corrupt")) shared[(0x50000+12)/4]=~0u;
    if (is("hot")) {host_smp2p_init_out(&dsp,make_item(481,340),3,0); host_smp2p_add_entry(&dsp,"slave-kernel"); host_smp2p_update(&dsp,0,2,2);}
    db[0]=1; db[1]=0x0c0330db; db[2]=3; db[3]=0x30048;
    for (int i=0;i<2;i++) {auto row=db+36+6*i; memcpy(row,i?"lcx.lvl":"lmx.lvl",8); row[4]=0x30020+4*i; row[5]=(i<<19)|18;
        // corners 0,16,48,...: nine levels
        }
    // aux tables: header area starts at 144, aux after 3 headers of 24 bytes
    memcpy(db+48,"xo.lvl",7); db[52]=0x30028;
    auto aux=(uint16_t *)(db_+144+0x48); for (int i=0;i<2;i++) for (int k=0;k<9;k++) aux[i*8/1+k+(i?1:0)]=0;
    for (int i=0;i<2;i++) {db[36+6*i+5]=(uint32_t)((i*18)<<16)|18; for (int k=0;k<9;k++) aux[i*9+k]=(uint16_t)(k*32);}
    tcs[0]=2<<16; tcs[3]=(8<<12)|(2<<27); for (int i=0;i<3;i++) tcs[(0xd18+i*0x2a0)/4]=1;
    memset(memory_,0xa5,sizeof memory_);
    // SMMU as the port leaves it: audio in slot 1, Wi-Fi in slot 3, the rest faulting.
    auto R=[](unsigned o)->uint32_t & {return smmuReg[o/4];};
    R(0x20)=0x4c017e71; R(0x24)=0x6000004b; R(0x28)=0x5111; R(0)=0x200406;
    for (unsigned i=0;i<113;i++) R(0xc00+4*i)=0x20000;
    R(0x800)=0x80000000; R(0xc00)=73; R(0x800+4*112)=0x800000e0; R(0xc00+4*112)=74; R(0x800+4*111)=0x800005b6; R(0xc00+4*111)=6; R(0x800+4*110)=0x800005a3; R(0xc00+4*110)=7;
    R(0x804)=0x80001801; R(0xc04)=8; R(0x80c)=0x80001c01; R(0xc0c)=10;
    if (is("overlap")) R(0x80c)=0x80400501;                                                        // mask covers 0x541
    if (is("noslot")) for (unsigned i=1;i<110;i++) {R(0x800+4*i)=0x80002000+i; R(0xc00+4*i)=20;}
}
static int sys(int (*h)(sysctl_oid *,void *,int,sysctl_req *),const int *v,int *old=nullptr) {sysctl_req r={v,v?4u:0u,old,4}; return h(nullptr,nullptr,0,&r);}
static int set(int v) {return sys(control,&v);}
static std::string text(int (*h)(sysctl_oid *,void *,int,sysctl_req *),int which=0) {char b[1100]={}; sysctl_req r={nullptr,0,b,sizeof b}; int rc; while ((rc=h(nullptr,nullptr,which,&r))==EAGAIN) usleep(1000); assert(!rc); return b;}
static int put_dev(unsigned node,const void *p,size_t n,off_t at=0) {uio u={(uint8_t *)p,(user_ssize_t)n,at,UIO_WRITE}; int rc=registered->d_write(node,&u,0); assert(rc||!u.n); return rc;}
static int get_dev(unsigned node,void *p,size_t n,size_t *was,off_t at=0) {uio u={(uint8_t *)p,(user_ssize_t)n,at,UIO_READ}; int rc=registered->d_read(node,&u,0); *was=n-(size_t)u.n; return rc;}
static int send_frame(unsigned ch,std::string d) {slpi_frame f={(uint16_t)ch,0,(uint32_t)d.size()}; std::string m((char *)&f,sizeof f); return put_dev(1,(m+d).data(),8+d.size());}
static bool wait_for(unsigned s,int msec=9000) {while (slpi_current()!=s && msec-->0) usleep(1000); return slpi_current()==s;}
int main(int argc,char **argv) {
    assert(argc==2); scenario=argv[1]; fixture();
    std::string fw(SLPI_BYTES,0); auto f=fopen(FIRMWARE("slpi.mbn"),"rb"); assert(f&&fread(&fw[0],1,fw.size(),f)==fw.size()); fclose(f);
    is_root=false; assert(set(1)==EPERM); is_root=true;
    assert(set(2)==EBUSY && set(3)==EBUSY && set(4)==EINVAL && !set(0) && !set(1) && made==3 && registered);
    assert(slpi_current()==SlpiUpload && registered->d_open(1,FREAD|FWRITE,0,nullptr)==ENXIO && registered->d_open(2,FREAD|FWRITE,0,nullptr)==ENXIO);
    is_root=false; assert(registered->d_open(0,FWRITE,0,nullptr)==EPERM); is_root=true;
    assert(registered->d_open(0,FREAD|FWRITE,0,nullptr)==EPERM && !registered->d_open(0,FWRITE,0,nullptr) && set(2)==EINVAL);
    std::string bad=fw; bad[5000000]^=1;
    for (size_t at=0;at<bad.size();at+=65536) assert(!put_dev(0,bad.data()+at,std::min<size_t>(65536,bad.size()-at)));
    assert(put_dev(0,"x",1)==EFBIG && set(2)==EAUTH && !pas && !set(1));
    for (size_t at=0;at<fw.size();at+=65536) assert(!put_dev(0,fw.data()+at,std::min<size_t>(65536,fw.size()-at)));
    registered->d_close(0,FWRITE,0,nullptr);
    assert(!set(2)); usleep(20000);
    if (is("corrupt")||is("hot")) {assert(wait_for(SlpiFailed)&&!pas&&!bells); goto good;}
    assert(wait_for(SlpiArmed) && !pas && !bells && rail[0]==3 && rail[1]==4);                       // the survey changes nothing
    if (is("noadsp")) {assert(set(3)==EBUSY &&     /* never EAGAIN: macOS repeats such a sysctl for ever */ slpi_current()==SlpiArmed && !pas); assert(!set(0)&&slpi_current()==SlpiStopped); goto good;}
    assert(!set(3));
    if (is("busy")||is("qmp")||is("fault")||is("init")||is("auth")||is("stuck")||is("fatal")) {
        assert(wait_for(SlpiFailed,12000)); auto s=text(status); printf("  %s\n",s.c_str());
        assert(pas==(is("busy")||is("qmp")?0:is("init")?1:3)); assert(!enabledBank()); goto good;
    }
    if (is("dies")||is("garbage")) {
        assert(wait_for(SlpiFailed)); auto s=text(status); printf("  %s\n",s.c_str());
        if (is("dies")) assert(s.find("crash=err: sns test")!=std::string::npos && (s.find("slave=0x3")!=std::string::npos||s.find("slave=0x7")!=std::string::npos));
        char b[64]; size_t n; assert(get_dev(1,b,64,&n)==ENXIO || n); goto good;
    }
    assert(wait_for(SlpiLive));
    {
        assert(!registered->d_open(1,FREAD|FWRITE,0,nullptr) && registered->d_open(1,FREAD|FWRITE,0,nullptr)==EBUSY);
        int limit=3000; while (!(slpi_channel_up(0)&&slpi_channel_up(1)) && limit--) usleep(1000); assert(limit>0);
        assert(send_frame(2,"x")==EINVAL && put_dev(1,"abc",3)==EMSGSIZE && send_frame(0,"")==EINVAL && send_frame(0,std::string(4097,'x'))==EMSGSIZE);
        static uint8_t in[8+0x4400]; size_t n; unsigned echoes=0;
        // Both channels at once, more than the remote has intents for, sizes up to its largest.
        for (unsigned i=0;i<60;i++) {assert(!send_frame(0,std::string(1+(i*37)%2000,char('a'+i%26)))); if (i<40) assert(!send_frame(1,std::string(40,char('A'+i%26))));}
        int idle=0;
        while (echoes<100 && idle<30) {assert(!get_dev(1,in,sizeof in,&n)); if (!n) {idle++; continue;} idle=0; slpi_frame g; memcpy(&g,in,8); assert(g.channel<2&&!g.zero&&n==8+g.length&&!memcmp(in+8,"echo:",5)); echoes++;}
        size_t a=0,b=0; for (char c:got[0]) a+=c=='|'; for (char c:got[1]) b+=c=='|';
        printf("  delivered %zu+%zu, answered %u, echoes read %u\n",a,b,resumed,echoes);
        assert(a==60 && b==40 && echoes==resumed && resumed>20);
        // The remote's largest packets reach the reader whole. A reader with too little room loses nothing.
        bool noRoute=is("overlap")||is("noslot");
        if (noRoute) assert(registered->d_open(2,FREAD|FWRITE,0,nullptr)==ENXIO);
        else {
            assert(!registered->d_open(2,FREAD|FWRITE,0,nullptr));
            assert(reg(0x800+4*109)==0x80000541 && reg(0xc00+4*109)==9);
            std::string data(40000,0); for (size_t i=0;i<data.size();i++) data[i]=char(i*7+i/251);
            assert(!put_dev(2,data.data(),data.size(),16000)); for (size_t i=0;i<data.size();i++) assert(*walk(uint32_t(0x90000000+16000+i))==(uint8_t)data[i]);
            *walk(0x903fffff)=0x77; *walk(0x90000000)=0x66; char c; assert(!get_dev(2,&c,1,&n,0x3fffff)&&n==1&&c==0x77&&!get_dev(2,&c,1,&n,0)&&c==0x66);
            assert(!get_dev(2,&c,1,&n,0x400000)&&!n&&put_dev(2,&c,1,0x400000)==EFBIG);
            assert(!walk(0x8ffff000)&&!walk(0x90400000)&&!walk(0)&&!walk(0x50000000));
        }
        usleep(1200000); auto s=text(status); printf("  %s\n",s.c_str());
        assert(s.find("ipcrtr=up fastrpc=up")!=std::string::npos && s.find(noRoute?"arena=off":"arena=ready")!=std::string::npos && s.find("unserved=sysmon_slpi")!=std::string::npos);
        assert(s.find("votes=released")!=std::string::npos && rail[0]==3 && rail[1]==4 && peak[0]==8 && peak[1]==8);
        int m=6,old=0; assert(!sys(mode_control,&m)&&!sys(mode_control,nullptr,&old)&&old==6); m=63; assert(!sys(mode_control,&m)); m=64; assert(sys(mode_control,&m)==EINVAL);
        assert(text(board_control,1)=="none yet"); const char v[]="x=1.00"; sysctl_req r={v,6,nullptr,0}; assert(!board_control(nullptr,nullptr,1,&r)); auto t=text(board_control,1); assert(t.substr(0,7)=="age_ms="&&t.substr(t.size()-7)==" x=1.00");
        assert(set(1)==EBUSY&&set(3)==EBUSY);
        registered->d_close(1,0,0,nullptr); assert(!registered->d_open(1,FREAD|FWRITE,0,nullptr));
        assert(!set(0)&&wait_for(SlpiStopped)); assert(get_dev(1,in,sizeof in,&n)==ENXIO||n); assert(send_frame(0,"x")==ENXIO);
        assert(noRoute||reg(0x800+4*109)==0x80000541);                                                     // the mapping stays with the DSP
        assert(set(1)==EBUSY);
    }
good:
    ended=true; pthread_join(worker_thread,nullptr); assert(!leases&&!route);
    assert(*(uint32_t *)(lock_+0x3000)==0||is("busy"));
    if (!is("fault")&&!is("stuck")&&!is("garbage")) assert(rail[0]==3&&rail[1]==4);
    printf("PASS %s state=%u PAS calls=%d\n",argv[1],slpi_current(),pas); return 0;
}
