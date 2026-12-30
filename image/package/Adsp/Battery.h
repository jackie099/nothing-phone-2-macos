// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
enum Field { Status, Present, Capacity, Voltage, Current, Usb, Temperature, UsbVoltage, UsbCurrent, Count, // from Temperature on: nice to have
    // Not every time, see Round. From Chengdong-Yu/UniXNU-pong 93c2abb, drivers/PongPower/{ShengBattmgr.c,PongBattery.cpp}.
    TimeToFull=Count, TimeToEmpty, UsbType, UsbMost, UsbLimit, Charge, ChargeFull, ChargeDesign, Cycles, Health, Life, Rate, RateMost, All };
struct Sample {
    int32_t value[All];
    unsigned valid;
    bool complete() const {
        return (valid&63)==63 && value[Present]==1 && value[Status]>=0 && value[Status]<=4 &&
            value[Capacity]>=0 && value[Capacity]<=10000 && value[Voltage]>=2000000 &&
            value[Voltage]<=5000000 && value[Current]>=-20000000 && value[Current]<=20000000 &&
            (value[Usb]==0 || value[Usb]==1);
    }
    int percent() const {return (value[Capacity]+50)/100;}
    int mv() const {return value[Voltage]/1000;}
    int ma() const {return value[Current]/1000;}  // + while charging, in the DSP's report and in Apple's Amperage
    bool temp() const {return (valid&(1u<<Temperature)) && value[Temperature]>=-4000 && value[Temperature]<=9000;}
    // What the cable delivers. With a full battery and no battery current this is all the phone uses.
    bool has(unsigned f) const {return valid>>f&1;}
    // Minutes to a full battery with a cable, to an empty one without. -1: the gauge has no answer (0, negative or huge).
    int minutes() const {
        const unsigned f=value[Usb] ? TimeToFull : TimeToEmpty;
        if (value[Status]==4) return 0;
        return has(f) && value[f]>0 && value[f]<100*3600 ? value[f]/60 : -1;
    }
    int mah(unsigned f) const {return has(f) && value[f]>0 && value[f]<=20000000 ? value[f]/1000 : 0;}
    int cycles() const {return has(Cycles) && value[Cycles]>0 && value[Cycles]<100000 ? value[Cycles] : 0;}
    // What is left of the design capacity in percent, and whether that and the gauge's own word (0 unknown, 1 good, 11 warm, 12 cool) are fine.
    // From UniXNU-sheng, package/ShengBattmgr.c.
    int left() const {
        if (has(Life) && value[Life]>=1 && value[Life]<=120) return value[Life]>100 ? 100 : value[Life];
        const int full=mah(ChargeFull),design=mah(ChargeDesign);
        const int percent=full && design ? int((int64_t(full)*100+design/2)/design) : 0;
        return percent>100 ? 100 : percent;
    }
    bool good() const {
        const int word=has(Health) ? value[Health] : 0;
        return (word==0 || word==1 || word==11 || word==12) && (!left() || left()>=80);
    }
    // macOS warns at the first and expects the phone to go off or to sleep at the second. From UniXNU-sheng, package/ShengBattmgr.c.
    bool low() const {return !value[Usb] && percent()<=10;}
    bool empty() const {return !value[Usb] && percent()<=2;}
    // What the charger offers, not what the phone takes, which is nothing once the battery is full.
    int adapterMa() const {
        int ma=mah(UsbMost);
        const int limit=mah(UsbLimit);
        return limit && (!ma || limit<ma) ? limit : ma;
    }
    int adapterMv() const {return input() ? value[UsbVoltage]/1000 : 0;}
    // Linux' kind of charger (1 computer, 2 charger, 3 charging port, 5 USB-C, 6-8 USB-PD) as the kIOPSFamilyCode of macOS.
    uint32_t family() const {
        switch (has(UsbType) ? value[UsbType] : 0) {
        case 1: return 0xe0004000u;
        case 2: return 0xe0004004u;
        case 3: return 0xe0004005u;
        case 5: return 0xe0004009u;
        case 6: case 7: case 8: return 0xe000400au;
        default: return 0xe0004007u;
        }
    }
    bool input() const {return ((valid>>UsbVoltage)&3)==3 && value[UsbVoltage]>=0 && value[UsbVoltage]<=25000000 && value[UsbCurrent]>=-10000000 && value[UsbCurrent]<=10000000;}
    // 1 a cable is plugged in, 0 none, -1 nobody can say. For the first minutes the firmware may call a computer's cable offline although there
    // are 4.8 V on it, so "none" needs the voltage too.
    int cable() const {
        if (!has(Usb) || value[Usb]) return has(Usb) ? 1 : -1;
        return !has(UsbVoltage) || value[UsbVoltage]<0 ? -1 : value[UsbVoltage]>=2000000;
    }
    const char *state() const {
        const char *names[]={"unknown","charging","discharging","not-charging","full"};
        return names[(unsigned)value[Status]<=4 ? value[Status] : 0];
    }
};
// Which of the other fields a round of questions asks, every 5 s. The times and the charger: when the cable changes, and once a minute.
// Capacity, cycles and health: every ten minutes. What is not asked keeps its last answer, but nothing about a cable outlives that cable.
struct Round {
    unsigned number;
    int cable;
    bool often,seldom,measuring;
    void begin(Sample &s) {s.valid&=~((1u<<Count)-1);}
    void known(Sample &s) {
        const int now=s.value[Usb]==1;
        const bool changed=!number || cable!=now;
        cable=now;
        often=changed || number%12==0;
        seldom=number%120==0;
        ++number;
        if (changed) s.valid&=~(1u<<TimeToFull|1u<<TimeToEmpty|1u<<UsbType|1u<<UsbMost|1u<<UsbLimit);
    }
    bool asks(unsigned f) const {
        if (f<Count) return true;
        if (f==Rate) return often;
        if (f>=Charge) return seldom || (f==Charge && measuring);
        return often && (f==TimeToEmpty ? !cable : cable);
    }
};
// Each report to macOS wakes powerd, the menu bar and more. What a person sees change goes out at once, the rest once a minute, as with Apple's batteries.
struct Report {
    uint64_t next;
    unsigned shown;
    bool due(const Sample &s,uint64_t now,bool held=false) {
        const unsigned seen=1u<<31 | unsigned(held)<<14 | unsigned(s.percent()) | unsigned(s.value[Status])<<8 | unsigned(s.value[Usb])<<12 | unsigned(s.good())<<13;
        if (seen==shown && now<next) return false;
        shown=seen;
        next=now+60000;
        return true;
    }
};
// Nothing is taken from the cable although it stays in: for a while, to measure what the phone uses, or down to the wanted charge, see Hold.
// Nothing's own switch (usb_charger_en in its qti_battery_charger.c, USB_CHARGE_ENABLE).
struct Pause {
    uint64_t until;     // ms, 0 never
    bool paused;        // the firmware agreed
    unsigned refused;
    bool due(uint64_t now,bool drain=false) const {return (now<until || (drain && !refused))!=paused;}
    void done(bool pause,bool agreed) {
        if (agreed) paused=pause;
        else if (pause) until=0;    // no second try; taking it back is tried until it works
        if (!agreed) ++refused;
    }
};
// A battery that is always full wears out, and this phone stays on its cable for days. From the wanted charge on nothing goes into the battery and
// the phone lives off the cable. Nothing's scenario_fcc (USB_SCENARIO_FCC, in mA), which LineageOS for this phone uses for its charging control: 0, and
// 9000 to charge, the firmware's own most. The limit for hot phones (BATT_CHG_CTRL_LIM) is agreed to and changes nothing.
struct Hold {
    unsigned percent;   // 0 off
    bool held;          // the firmware agreed
    unsigned refused;
    uint64_t again;     // ms: said once more every ten minutes, should a new cable have made the firmware forget
    // Two percent below the limit it charges again.
    bool wants(const Sample &s) const {
        return percent && s.value[Usb]==1 && most(s) && s.percent()+(held ? 1 : 0)>=int(percent);
    }
    // A battery that is fuller than that is used down to it first, as on a MacBook.
    bool drains(const Sample &s,bool already) const {
        return percent && s.complete() && s.value[Usb]==1 && s.percent()>int(percent)+(already ? 0 : 2);
    }
    static int32_t most(const Sample &s) {return s.has(RateMost) && s.value[RateMost]>=500000 && s.value[RateMost]<=20000000 ? s.value[RateMost]/1000 : 0;}
    bool due(const Sample &s,uint64_t now) const {
        if (!s.complete()) return false;
        const bool want=wants(s);
        return want!=held ? !refused || now>=again : held && now>=again;
    }
    int32_t rate(const Sample &s) const {return wants(s) ? 0 : most(s);}
    void done(int32_t rate,bool agreed,uint64_t now) {
        if (agreed) {held=!rate; refused=0;}
        else ++refused;
        again=now+(agreed ? 600000 : 60000);
    }
};
// SM8350 wire protocol used by SM8475. One request outstanding.
// No notification subscription and no externally supplied owner/opcode/property.
struct Query {
    uint32_t words[6];
    unsigned field;         // All: something is set, see Pause and Hold
    bool pending, answered, agreed;
    void supply(bool on) {
        field=All;
        words[0]=32778; words[1]=1; words[2]=0x33; words[3]=0; words[4]=15; words[5]=on;
        pending=answered=agreed=false;
    }
    void rate(int32_t milliamps) {
        field=All;
        words[0]=32778; words[1]=1; words[2]=0x33; words[3]=0; words[4]=16; words[5]=(uint32_t)milliamps;
        pending=answered=agreed=false;
    }
    bool rates() const {return field==All && words[4]==16;}
    void prepare(unsigned f) {
        const unsigned properties[All]={0,2,4,7,9,0,12,1,3,19,20,7,4,5,14,17,16,15,1,5,16,11};
        field=f;
        words[0]=32778; words[1]=1; words[2]=f==Usb || f==UsbVoltage || f==UsbCurrent || (f>=UsbType && f<=UsbLimit) || f==Rate ? 0x32 : 0x30;
        words[3]=0; words[4]=properties[f]; words[5]=0;
        pending=answered=agreed=false;
    }
    static uint32_t get(const uint8_t *p) {
        return p[0]|uint32_t(p[1])<<8|uint32_t(p[2])<<16|uint32_t(p[3])<<24;
    }
    void receive(Sample &s,const uint8_t *p,unsigned n) {
        if (!pending || answered || n!=24 || get(p)!=words[0] || get(p+4)!=1 ||
            get(p+8)!=words[2] || get(p+12)!=words[4]) return;
        answered=true;
        if (field==All) {agreed=get(p+20)==0;return;}
        s.valid&=~(1u<<field);
        if (get(p+20)==0) {
            s.value[field]=(int32_t)get(p+16);
            s.valid|=1u<<field;
        }
    }
};
bool publishBattery(const Sample &,bool held);
// The two who may want a limit: 0 is kern.pong_battery_limit, 1 System Settings. In percent, 0 or 100 for none; the lower one counts.
void pong_battery_wish(unsigned who,unsigned percent);
inline unsigned lowerLimit(unsigned a,unsigned b) {
    a=a<100 ? a : 0; b=b<100 ? b : 0;
    return !a || (b && b<a) ? b : a;
}
void pong_smc_publish();
void staleBattery();
