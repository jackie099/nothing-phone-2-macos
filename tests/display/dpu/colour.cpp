// The colour matrix of macOS on its way to the display controller (PongColour.h), on the register model of test.cpp.
#define main regression
#include "test.cpp"
#undef main
#include <cmath>
using PongColour::Matrix;using PongColour::Plain;using PongColour::Wish;
static void fixed(const double (&m)[9],int64_t *out) {for(unsigned i=0;i<9;i++)out[i]=std::llround(m[i]*4294967296.0);}
static double value(unsigned w) {assert(!(w>>18));return double(int32_t(w<<14)>>14)/32768;}
static Matrix carried(const double (&night)[9],const double (&filter)[9],bool inverse=false) {
    Wish w={};fixed(night,w.night);fixed(filter,w.filter);w.inverse=inverse;return PongColour::carried(w);
}
static bool ask(const double (&m)[9]) {uint64_t raw[3][3];fixed(m,(int64_t *)raw);return pong_dpu_matrix(9,&raw)==kIOReturnSuccess;}
static bool filter(const double (&m)[9]) {int64_t raw[15]={};fixed(m,raw+3);return pong_dpu_filter(raw)==kIOReturnSuccess;}
// Night Shift at 2700 K in linear Display P3, the greyscale filter, one with negative parts and the identity.
static const double Warm[9]={.7529,.2179,.0293,-.0072,.4862,.0079,-.0017,-.0036,.1539},
    Grey[9]={.2126,.7152,.0722,.2126,.7152,.0722,.2126,.7152,.0722},
    Mixed[9]={1.5,-.4,-.1,.2,.9,-.3,-.6,-.2,-.1},Same[9]={1,0,0,0,1,0,0,0,1},Huge[9]={9,0,0,0,-9,0,0,0,1};
static void numbers() {
    double worst=0;
    for(const auto *night:{&Warm,&Grey,&Mixed,&Same})for(const auto *last:{&Same,&Grey,&Mixed,&Warm}) {
        const Matrix got=carried(*night,*last),turned=carried(*night,*last,true);
        for(unsigned row=0;row<3;row++) {
            double line[3]={},white=0;
            for(unsigned i=0;i<9;i++)line[i%3]+=(*last)[3*row+i/3]*(*night)[i]; // the filter comes last
            const double sum=line[0]+line[1]+line[2],by=sum>1/64.?std::pow(sum,1/2.2-1):sum>0?std::pow(1/64.,1/2.2-1):1;
            for(unsigned i=0;i<3;i++) {
                const double v=value(got.word[3*i+row]);
                worst=std::max(worst,std::fabs(v-line[i]*by));white+=v;
                assert(v==-value(turned.word[3*i+row]));
            }
            // The block takes the factors input by input (red, green and blue screens on the phone, 2026-12-30). Grey stays exactly what linear light would give.
            if(sum>1/64.)assert(std::fabs(white-std::pow(sum,1/2.2))<4e-4);
            // Inverted: black becomes this line's white, white becomes black.
            assert(!got.add[row] && std::fabs(double(turned.add[row])/PongColour::One-std::min(1.,std::max(0.,white)))<1e-3);
        }
    }
    assert(worst<6e-4);
    assert(carried(Same,Same)==Plain && PongColour::carried(PongColour::Nothing)==Plain);
    const Matrix h=carried(Huge,Same);
    assert(h.word[0]<=0x1ffff && h.word[4]==0x20001 && h.word[8]==0x8000); // clamped to what S3.15 holds
    for(double s=1/64.;s<3;s*=1.01)assert(std::fabs(PongColour::lift(uint32_t(s*65536))/65536./std::pow(uint32_t(s*65536)/65536.,-6/11.)-1)<2e-4);
    printf("PASS numbers, largest error %.1e\n",worst);
}
static void again() { // through(4) once more, later on the same clock
    assert(!pong_dpu_request(1));device.tick(&boot,true);
    setTime(us+SampleUs);device.tick(&boot,true);assert(stats.ready.get()==1);
    for(unsigned n=2;n<=4;n++){step(n);assert(stats.ready.get()==n);}
}
static void flips() {
    handoff();ignoreHint=true;through(4);
    assert(show(0) && show(1));
    unsigned at=writes.size();
    assert(ask(Same) && show(0) && writes.size()==at+4 && !shownColour.on);      // nothing asked, nothing written
    assert(ask(Warm));assert(!shownColour.on);
    at=writes.size();
    assert(show(1) && writes.size()==at+4+14 && shownColour.on);
    uint64_t raw[3][3];fixed(Warm,(int64_t *)raw);
    const Matrix want=carried(Warm,Same);
    for(unsigned i=0;i<9;i++)assert(shownColour.word[i]==want.word[i]);
    at=writes.size();
    for(unsigned i=0;i<20;i++)assert(ask(Warm) && show(i%2));                    // the same again costs nothing
    assert(writes.size()==at+80 && shownColour.on);
    for(unsigned i=1;i<=30;i++) {                                                 // a ramp: one matrix a frame, each complete
        double m[9];for(unsigned k=0;k<9;k++)m[k]=Same[k]+(Warm[k]-Same[k])*(30-i)/30;
        assert(ask(m) && show(i%2));
        const Matrix w=carried(m,Same);
        assert(shownColour.on==(i<30));
        if(shownColour.on)for(unsigned k=0;k<9;k++)assert(shownColour.word[k]==w.word[k]);
    }
    assert(ask(Warm) && show(1) && shownColour.on && !stats.blocked.get());
    step(0);back();assert(!shownColour.on && !r[Pcc]);                           // the firmware gets its picture back untinted
    again();assert(show(0) && shownColour.on);                // and the next climb has the colour from its first frame
    char msg[600];assert(pong_dpu_colour_format(msg,sizeof(msg))>0 && strstr(msg,"ready=1") && strstr(msg," on=1") && strstr(msg,"bad=0"));puts(msg);
    assert(pong_dpu_colour(0)==0 && show(1) && !shownColour.on && pong_dpu_colour(1)==0 && show(0) && shownColour.on);
    step(0);back();assert(ask(Same));
    // Only place 9, only a matrix.
    assert(pong_dpu_matrix(6,&raw)!=kIOReturnSuccess && pong_dpu_matrix(9,nullptr)!=kIOReturnSuccess);
    // Greyscale and Invert colours, over Night Shift and alone, and off again.
    auto shown=[](const Matrix &w) {
        for(unsigned i=0;i<9;i++)if(shownColour.word[i]!=w.word[i] || shownColour.add[i/3]!=w.add[i/3])return false;
        return shownColour.on;
    };
    ignoreHint=true;again();
    assert(ask(Warm) && filter(Grey) && show(0) && shown(carried(Warm,Grey)));
    assert(!pong_dpu_remap(1) && show(1) && shown(carried(Warm,Grey,true)));
    assert(ask(Same) && show(0) && shown(carried(Same,Grey,true)));
    assert(!pong_dpu_filter(nullptr) && show(1) && shown(carried(Same,Same,true)));
    assert(shownColour.add[0]==PongColour::One && shownColour.word[0]==0x38000 && !shownColour.word[1]);
    assert(!pong_dpu_remap(0) && show(0) && !shownColour.on);
    step(0);back();
    puts("PASS written once, together with a frame, off again on the way back");
}
static void strangers() {
    // Another mixer, a matrix or a constant that the firmware left: the picture runs, the block is never written.
    for(auto [a,v]:std::map<unsigned,unsigned>{{Pcc,1},{Pcc+4,5},{Pcc+0x34,5},{M+Ctl,0},{M+Ctl+4,1}}) {
        handoff();r[a]=v;ignoreHint=true;assert(ask(Warm));through(4);assert(show(0) && show(1) && !shownColour.on);
        for(unsigned w:writes)assert(w<Pcc || w>=Pcc+0x90);
        step(0);back();
    }
    // A store that never arrives: back to the firmware's picture, without colour.
    for(unsigned off:{0u,0x10u,0x30u}) {
        handoff();ignoreHint=true;assert(ask(Warm));through(4);assert(!shownColour.on);
        stall=Pcc+off;assert(!show(0));back();assert(!shownColour.on && !r[Pcc]);
    }
    assert(ask(Same));
    puts("PASS foreign state is left alone, a lost store rolls back");
}
int main() {setbuf(stdout,nullptr);assert(!pong_dpu_request(9));numbers();flips();strangers();}
