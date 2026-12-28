// SPDX-License-Identifier: BSD-2-Clause-Patent
// The messages between VideoToolbox and the kernel's side of its paravirtualized decoder. Derived from UniXNU QcomIris d037ff9,
// kernel/VtWire.h (same licence), which has them from a recording of Apple's own two halves. Reading was rewritten for messages
// that are made to do harm: nothing here reads outside of [p,p+n) whatever the bytes say, and tests/media/iris/vttest.cpp tries.
//   A message is a row of atoms (size, four letters, body), big endian. The first is 'vtpv', 48 bytes: message type, flags (1 a
//   program's request, 4 our reply, 2 our request, 8 the program's reply, 16 more to come, 0 one way), the session's UUID, the
//   request's number.
//   The others are 'para': a key, a type and the value: "=s32" "=u32" "=s64" "=uui" "=pls" (a binary property list) "=fds"
//   (a QuickTime ImageDescription) "=sbf" (a sample buffer, atoms again).
#pragma once
#include <stdint.h>
#include <string.h>

namespace vtwire {
constexpr uint32_t cc(const char (&s)[5])
{
    return uint32_t(uint8_t(s[0]))<<24|uint32_t(uint8_t(s[1]))<<16|uint32_t(uint8_t(s[2]))<<8|uint8_t(s[3]);
}
inline uint32_t be16(const uint8_t *p) {return uint32_t(p[0])<<8|p[1];}
inline uint32_t be32(const uint8_t *p) {return uint32_t(p[0])<<24|uint32_t(p[1])<<16|uint32_t(p[2])<<8|p[3];}
inline uint64_t be64(const uint8_t *p) {return uint64_t(be32(p))<<32|be32(p+4);}
inline void put32(uint8_t *p,uint32_t v) {p[0]=uint8_t(v>>24);p[1]=uint8_t(v>>16);p[2]=uint8_t(v>>8);p[3]=uint8_t(v);}
inline void put64(uint8_t *p,uint64_t v) {put32(p,uint32_t(v>>32));put32(p+4,uint32_t(v));}

enum : uint32_t {Request=1, HostRequest=2, Reply=4, GuestReply=8, More=16};
constexpr uint32_t HeaderBytes=48;

// ---- Reading ----
struct Bytes {const uint8_t *p=nullptr; uint32_t n=0;};
struct Atom {uint32_t type=0; Bytes body;};
inline bool next(Bytes &rest,Atom &a)           // the first atom of rest, which loses it; false at the end or at a wrong size
{
    if (rest.n<8) return false;
    const uint32_t size=be32(rest.p);
    if (size<8 || size>rest.n) return false;
    a.type=be32(rest.p+4);
    a.body={rest.p+8,size-8};
    rest={rest.p+size,rest.n-size};
    return true;
}
inline bool find(Bytes in,uint32_t type,Bytes &out)
{
    for (Atom a;next(in,a);) if (a.type==type) {out=a.body;return true;}
    return false;
}
struct Header {uint32_t type=0,flags=0; uint8_t uuid[16]={}; uint64_t request=0;};
inline bool header(Bytes m,Header &h)
{
    if (m.n<HeaderBytes || be32(m.p)!=HeaderBytes || be32(m.p+4)!=cc("vtpv")) return false;
    h.type=be32(m.p+8);
    h.flags=be32(m.p+12);
    memcpy(h.uuid,m.p+16,16);
    h.request=be64(m.p+32);
    return true;
}
struct Param {uint32_t type=0; Bytes value;};
inline bool param(Bytes m,uint32_t key,Param &out)
{
    for (Atom a;next(m,a);) {
        if (a.type!=cc("para") || a.body.n<8 || be32(a.body.p)!=key) continue;
        out={be32(a.body.p+4),{a.body.p+8,a.body.n-8}};
        return true;
    }
    return false;
}
inline bool paramS64(Bytes m,uint32_t key,int64_t &v)
{
    Param p;
    if (!param(m,key,p) || p.type!=cc("=s64") || p.value.n<8) return false;
    v=int64_t(be64(p.value.p));
    return true;
}
inline bool paramS32(Bytes m,uint32_t key,int32_t &v)
{
    Param p;
    if (!param(m,key,p) || (p.type!=cc("=s32") && p.type!=cc("=u32")) || p.value.n<4) return false;
    v=int32_t(be32(p.value.p));
    return true;
}
// A property list that is nothing but a short ASCII string.
inline bool plistString(Bytes b,char *out,uint32_t room)
{
    if (b.n<8+1+1+32 || memcmp(b.p,"bplist00",8) || !room) return false;
    const uint8_t *trailer=b.p+b.n-32;
    const uint32_t end=b.n-32,width=trailer[6];                         // objects and their table are in [8,end)
    const uint64_t objects=be64(trailer+8),top=be64(trailer+16),table=be64(trailer+24);
    if (!width || width>8 || table<9 || table>=end || !objects || objects>(end-table)/width || top>=objects) return false;
    uint64_t at=0;
    for (uint32_t i=0;i<width;i++) at=at<<8|b.p[table+top*width+i];
    if (at<8 || at>=table || (b.p[at]&0xf0)!=0x50) return false;
    uint64_t length=b.p[at++]&15;
    if (length==15) {                                                   // the next object is the length, one or two bytes
        if (at>=table || (b.p[at]&0xf0)!=0x10 || (b.p[at]&15)>1) return false;
        const uint32_t bytes=1u<<(b.p[at++]&15);
        if (bytes>table-at) return false;
        length=0;
        for (uint32_t i=0;i<bytes;i++) length=length<<8|b.p[at++];
    }
    if (length>table-at || length>=room) return false;
    memcpy(out,b.p+at,size_t(length));
    out[length]=0;
    return true;
}
// The ImageDescription of a video format: codec, size, and the atoms behind it (avcC, hvcC, vpcC, colr...).
struct Description {uint32_t codec=0,width=0,height=0; Bytes extensions;};
inline bool description(Bytes b,Description &d)
{
    if (b.n<86) return false;
    const uint32_t size=be32(b.p);
    if (size<86 || size>b.n) return false;
    d={be32(b.p+4),be16(b.p+32),be16(b.p+34),{b.p+86,size-86}};
    return true;
}

// ---- Writing: a property list is built from the leaves up; at most 64 objects, strings are kept by address ----
class Plist {
public:
    int boolean(bool v) {return add(v ? True : False);}
    int integer(int64_t v) {const int n=add(Integer);if (n>=0) nodes[n].value=v;return n;}
    int string(const char *s) {const int n=add(String);if (n>=0) {nodes[n].text=s;nodes[n].count=uint16_t(strlen(s));}return n;}
    int array(const int *items,unsigned count) {return group(Array,items,nullptr,count);}
    int dict(const int *names,const int *values,unsigned count) {return group(Dict,names,values,count);}
    void clear() {used=kids_used=0;bad=false;}
    uint32_t write(int top,uint8_t *out,uint32_t room) const            // 0: does not fit
    {
        uint32_t at=0,offset[MostNodes];
        if (bad || top<0 || top>=used) return 0;
        auto put=[&](const void *p,uint32_t n) {if (n<=room && at<=room-n) memcpy(out+at,p,n);at+=n;};
        auto byte=[&](unsigned b) {const uint8_t v=uint8_t(b);put(&v,1);};
        auto mark=[&](unsigned kind,uint32_t count) {if (count<15) byte(kind|count);else {byte(kind|15);byte(0x10);byte(count);}};
        put("bplist00",8);
        for (int i=0;i<used;i++) {
            const Node &n=nodes[i];
            offset[i]=at;
            switch (n.kind) {
            case False: byte(8);break;
            case True: byte(9);break;
            case Integer: {uint8_t v[8];put64(v,uint64_t(n.value));byte(0x13);put(v,8);break;}
            case String: mark(0x50,n.count);put(n.text,n.count);break;
            case Array: case Dict:
                mark(n.kind==Array ? 0xa0 : 0xd0,n.count);
                for (unsigned k=0;k<n.count*(n.kind==Dict ? 2u : 1u);k++) byte(kids[n.first+k]);
                break;
            }
        }
        const uint32_t table=at;
        for (int i=0;i<used;i++) {byte(offset[i]>>8);byte(offset[i]);}
        uint8_t trailer[32]={};
        trailer[6]=2;trailer[7]=1;
        put64(trailer+8,uint64_t(used));put64(trailer+16,uint64_t(top));put64(trailer+24,table);
        put(trailer,32);
        return at<=room && table<=0xffff ? at : 0;
    }
private:
    enum Kind : uint8_t {False, True, Integer, String, Array, Dict};
    enum {MostNodes=64, MostKids=96};
    struct Node {Kind kind; uint16_t first,count; int64_t value; const char *text;};
    Node nodes[MostNodes];
    uint8_t kids[MostKids];
    int used=0;
    unsigned kids_used=0;
    bool bad=false;
    int add(Kind kind)
    {
        if (used==MostNodes) {bad=true;return -1;}
        nodes[used]=Node{kind,0,0,0,nullptr};
        return used++;
    }
    int group(Kind kind,const int *a,const int *b,unsigned count)
    {
        const int n=add(kind);
        if (n<0 || count>MostKids || kids_used+count*(b ? 2 : 1)>MostKids) {bad=true;return -1;}
        nodes[n].first=uint16_t(kids_used);
        nodes[n].count=uint16_t(count);
        for (unsigned k=0;k<2;k++) for (unsigned i=0;(k ? b : a) && i<count;i++) {
            const int from=(k ? b : a)[i];
            bad|=from<0;
            kids[kids_used++]=uint8_t(from);
        }
        return n;
    }
};
class Writer {
public:
    Writer(uint8_t *to,uint32_t most) : out(to),room(most) {}
    void header(uint32_t type,uint32_t flags,const uint8_t *uuid,uint64_t request)
    {
        uint8_t h[HeaderBytes]={};
        put32(h,HeaderBytes);put32(h+4,cc("vtpv"));put32(h+8,type);put32(h+12,flags);memcpy(h+16,uuid,16);put64(h+32,request);
        add(h,HeaderBytes);
    }
    void s32(uint32_t key,int32_t v) {uint8_t b[4];put32(b,uint32_t(v));para(key,cc("=s32"),b,4);}
    void u32(uint32_t key,uint32_t v) {uint8_t b[4];put32(b,v);para(key,cc("=u32"),b,4);}
    void s64(uint32_t key,int64_t v) {uint8_t b[8];put64(b,uint64_t(v));para(key,cc("=s64"),b,8);}
    void uuid(uint32_t key,const uint8_t *u) {para(key,cc("=uui"),u,16);}
    void uuids(uint32_t key,const uint8_t *u,uint32_t count) {para(key,cc("=uu+"),u,16*count);}
    void plist(uint32_t key,const Plist &p,int top)
    {
        const uint32_t start=used;
        para(key,cc("=pls"),nullptr,0);
        const uint32_t n=good ? p.write(top,out+used,room-used) : 0;
        if (!n) {good=false;return;}
        used+=n;
        put32(out+start,used-start);
    }
    bool ok() const {return good;}
    uint32_t size() const {return used;}
private:
    uint8_t *out;
    uint32_t room,used=0;
    bool good=true;
    void add(const void *p,uint32_t n)
    {
        if (!good || n>room-used) {good=false;return;}
        if (n) memcpy(out+used,p,n);
        used+=n;
    }
    void para(uint32_t key,uint32_t type,const uint8_t *value,uint32_t n)
    {
        uint8_t h[16];
        put32(h,16+n);put32(h+4,cc("para"));put32(h+8,key);put32(h+12,type);
        add(h,16);
        add(value,n);
    }
};
}  // namespace vtwire
