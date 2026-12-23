// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
enum Field { Status, Present, Capacity, Voltage, Current, Usb, Temperature, UsbVoltage, UsbCurrent, Count }; // from Temperature on: nice to have
struct Sample {
    int32_t value[Count];
    unsigned valid;
    bool complete() const {
        return (valid&63)==63 && value[Present]==1 && value[Status]>=0 && value[Status]<=4 &&
            value[Capacity]>=0 && value[Capacity]<=10000 && value[Voltage]>=2000000 &&
            value[Voltage]<=5000000 && value[Current]>=-20000000 && value[Current]<=20000000 &&
            (value[Usb]==0 || value[Usb]==1);
    }
    int percent() const {return (value[Capacity]+50)/100;}
    int mv() const {return value[Voltage]/1000;}
    int ma() const {return value[Current]/1000;}  // battmgr reports + while charging (observed 2026-12-21: status=charging raw_uA=+552000); Apple Amperage is + while charging
    bool temp() const {return (valid&(1u<<Temperature)) && value[Temperature]>=-4000 && value[Temperature]<=9000;}
    // What the cable delivers. With a full battery and no battery current this is all the phone uses.
    bool input() const {return ((valid>>UsbVoltage)&3)==3 && value[UsbVoltage]>=0 && value[UsbVoltage]<=25000000 && value[UsbCurrent]>=-10000000 && value[UsbCurrent]<=10000000;}
    const char *state() const {
        const char *names[]={"unknown","charging","discharging","not-charging","full"};
        return names[(unsigned)value[Status]<=4 ? value[Status] : 0];
    }
};
// SM8350 wire protocol used by SM8475. One request outstanding.
// No notification subscription and no externally supplied owner/opcode/property.
struct Query {
    uint32_t words[6];
    unsigned field;
    bool pending, answered;
    void prepare(unsigned f) {
        const unsigned properties[Count]={0,2,4,7,9,0,12,1,3};
        field=f;
        words[0]=32778; words[1]=1; words[2]=f==Usb || f==UsbVoltage || f==UsbCurrent ? 0x32 : 0x30;
        words[3]=0; words[4]=properties[f]; words[5]=0;
        pending=answered=false;
    }
    static uint32_t get(const uint8_t *p) {
        return p[0]|uint32_t(p[1])<<8|uint32_t(p[2])<<16|uint32_t(p[3])<<24;
    }
    void receive(Sample &s,const uint8_t *p,unsigned n) {
        if (!pending || answered || n!=24 || get(p)!=words[0] || get(p+4)!=1 ||
            get(p+8)!=words[2] || get(p+12)!=words[4]) return;
        answered=true;
        if (get(p+20)==0) {
            s.value[field]=(int32_t)get(p+16);
            s.valid|=1u<<field;
        }
    }
};
bool publishBattery(const Sample &);
void staleBattery();
