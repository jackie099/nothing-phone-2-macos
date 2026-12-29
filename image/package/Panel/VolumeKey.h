// SPDX-License-Identifier: BSD-2-Clause-Patent
// Uses only PMIC arbiter observer reads. PMK8350 HLOS 0x1310 bit 6
// is RESIN (Volume Down). PM8350 SID 1 GPIO6, 0x8800+5*0x100,
// active-low RT_STS bit 0 is Volume Up. Leave the boot pin setup alone.
extern "C" bool pong_volume_submit(unsigned);
// One step when a button goes down, then ten a second once it was held for half a second. What ends the hold (the button is
// let go, the other one or Power joins, the screen goes dark) ends the steps until the next press.
struct HoldRepeat {
    uint64_t at=0;
    bool due(bool pressed,bool held,uint64_t now) {
        if(!held || (!pressed && !at)){at=0;return false;}
        if(!pressed && now<at)return false;
        at=now+(pressed?500:100);
        return true;
    }
};
struct VolumeKeys {
    Debounce plus,minus;
    HoldRepeat repeat;
    int mode=0;
    bool mapped=false;
    Spmi::Window obs,core,config;
    bool find(){
        int apid=-1;
        unsigned owner=8;
        uint8_t type=0,subtype=0;
        if(!Spmi::lookup(core,config,0x18d,apid,owner)||
           !obs.open(Spmi::kObsrvr+0x20*unsigned(apid))||
           !Spmi::read(obs,4,type)||!Spmi::read(obs,5,subtype))return false;
        IOLog("pong-vol: PPID=18d apid=%d type=%x subtype=%x observer\n",apid,type,subtype);
        return type==0x10 && subtype>=0x10 && subtype<=0x15;
    }
    bool quiet() const {return !plus.raw && !minus.raw && !plus.pressed && !minus.pressed && (!mode || (plus.armed && minus.armed));}
    bool tick(int next,uint8_t pon,bool power){
        if(mode!=next){
            put(VolState,0);
            mode=next;
            plus={};minus={};repeat={};
            if(mode&&!mapped){if(!find())return false;mapped=true;}
            if(mode==2&&!pong_button_start())return false;
        }
        if(!mode)return true;
        uint8_t gpio;
        if(!Spmi::read(obs,0x10,gpio))return false;
        bool up=plus.edge(!(gpio&1)) && plus.pressed;
        bool down=minus.edge(pon&0x40) && minus.pressed;
        if(!plus.armed||!minus.armed)return true;
        put(VolState,1+int(plus.pressed)+2*int(minus.pressed));
        if(up)inc(VolPlus);
        if(down)inc(VolMinus);
        // Never synthesize a key chord or keep a volume key held. Any report wakes the display, and only the power key may: none while dark.
        const bool alone=plus.pressed!=minus.pressed && !power && !(pon&0x80) && mode==2 && get(VolMode)==2;
        if(repeat.due(up||down,alone && !pong_panel_dark(),nowMs())){
            if(!pong_volume_submit(plus.pressed?2:4))return false;
            return releaseKey();
        }
        return true;
    }
};
static VolumeKeys volKeys;
