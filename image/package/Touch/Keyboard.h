// SPDX-License-Identifier: BSD-2-Clause-Patent
// Boot keyboard. One eight-byte input report, five LED outputs, no report ID.
#pragma once
namespace PongKeys {
static const uint8_t descriptor[] = {
  0x05,1, 0x09,6, 0xa1,1, 0x05,7,
  0x19,0xe0, 0x29,0xe7, 0x15,0, 0x25,1, 0x75,1, 0x95,8, 0x81,2,
  0x95,1, 0x75,8, 0x81,3,
  0x95,5, 0x75,1, 0x05,8, 0x19,1, 0x29,5, 0x91,2,
  0x95,1, 0x75,3, 0x91,3,
  0x95,6, 0x75,8, 0x15,0, 0x25,0x65, 0x05,7, 0x19,0, 0x29,0x65, 0x81,0, 0xc0
};
struct Key { uint8_t usage,mods; };
static Key ascii(char c) {
  if (c>='a' && c<='z') return {uint8_t(c-'a'+4),0};
  if (c>='A' && c<='Z') return {uint8_t(c-'A'+4),2};
  static const char plain[]="1234567890 -=[]\\;'\x60,./";
  static const char upper[]="!@#$%^&*() _+{}|:\"~<>?";
  static const uint8_t codes[]={30,31,32,33,34,35,36,37,38,39,44,45,46,47,48,49,51,52,53,54,55,56};
  static_assert(sizeof(plain)==sizeof(upper) && sizeof(plain)==sizeof(codes)+1);
  for (unsigned i=0;i<sizeof(codes);++i) {
    if (plain[i]==c) return {codes[i],0};
    if (upper[i]==c) return {codes[i],2};
  }
  return {};
}
static Key named(char *s) {
  for (char *p=s;*p;p++) if (*p>='A' && *p<='Z') *p+=32;
  char *mods=s;
  while (*mods && *mods!=' ') ++mods;
  if (*mods) { *mods++=0; if (!*mods) return {}; }
  Key k={};
  if (s[0] && !s[1]) k=ascii(*s);
  static const struct { const char *name; uint8_t code; } keys[]={
    {"enter",40},{"return",40},{"escape",41},{"esc",41},{"backspace",42},{"delete",42},
    {"tab",43},{"space",44},{"capslock",57},{"home",74},{"pageup",75},{"forwarddelete",76},
    {"end",77},{"pagedown",78},{"right",79},{"left",80},{"down",81},{"up",82},
    {"f1",58},{"f2",59},{"f3",60},{"f4",61},{"f5",62},{"f6",63},
    {"f7",64},{"f8",65},{"f9",66},{"f10",67},{"f11",68},{"f12",69}
  };
  for (auto &e:keys) if (!strcmp(s,e.name)) k.usage=e.code;
  while (*mods) {
    char *m=mods;
    while (*mods && *mods!='+' && *mods!=',' && *mods!=' ') ++mods;
    if (*mods) { *mods++=0; if (!*mods) return {}; }
    if (!strcmp(m,"ctrl") || !strcmp(m,"control")) k.mods|=1;
    else if (!strcmp(m,"shift")) k.mods|=2;
    else if (!strcmp(m,"alt") || !strcmp(m,"option") || !strcmp(m,"opt")) k.mods|=4;
    else if (!strcmp(m,"cmd") || !strcmp(m,"command")) k.mods|=8;
    else return {};
  }
  return k;
}
static bool ready();
static bool send(const uint8_t (&bytes)[8]);
static bool release() {
  const uint8_t zero[8]={};
  for (unsigned i=0;i<3;++i) {
    bool ok=send(zero);
    IOSleep(12);
    if (ok) return true;
  }
  return false;
}
static int run(char *s) {
  bool type=!strncmp(s,"type ",5);
  Key key={};
  if (type) {
    s+=5;
    if (!*s || strlen(s)>128) return EINVAL;
    for (const char *p=s;*p;++p) if (!ascii(*p).usage) return EINVAL;
  } else if (!strncmp(s,"key ",4)) {
    key=named(s+4);
    if (!key.usage) return EINVAL;
  } else return EINVAL;
  if (!ready()) return ENXIO;
  if (!release()) return EIO;
  do {
    if (type) key=ascii(*s++);
    const uint8_t report[8]={key.mods,0,key.usage};
    bool ok=send(report);
    IOSleep(12);
    if (!release() || !ok) return EIO;
  } while (type && *s);
  return 0;
}
} // namespace PongKeys
extern "C" int pong_keyboard_inject(char *s) {
  static unsigned busy;
  if (__atomic_exchange_n(&busy,1u,__ATOMIC_ACQUIRE)) return EBUSY;
  int rc=PongKeys::run(s);
  __atomic_store_n(&busy,0u,__ATOMIC_RELEASE);
  return rc;
}
