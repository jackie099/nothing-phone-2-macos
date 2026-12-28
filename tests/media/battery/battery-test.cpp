// SPDX-License-Identifier: BSD-2-Clause-Patent
// Battery.h against a made-up charger firmware: which question goes out when, what is made of the answers, and that no answer of one cable is
// taken for another one's. The numbers of the properties are those of qti_battery_charger.c.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>
#include "Battery.h"

static int wrong;
#define SAY(ok, ...) do { if (!(ok)) { printf("WRONG: line %d: %s: ", __LINE__, #ok); printf(__VA_ARGS__); puts(""); ++wrong; } } while (0)

typedef std::pair<uint32_t, uint32_t> Property;         // 0x30 battery or 0x32 USB, number
static std::map<Property, int32_t> firmware;            // what it knows; anything else is refused
static std::vector<Property> asked;
static void put(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = uint8_t(v >> 8 * i); }

static Sample sample;
static Round rounds;
static void round() {                                   // as batteryTick() in Adsp.cpp
  Query q;
  asked.clear();
  rounds.begin(sample);
  for (unsigned f = 0; f < All; ++f) {
    if (!rounds.asks(f)) continue;
    q.prepare(f);
    q.pending = true;
    SAY(q.words[0] == 32778 && q.words[1] == 1 && !q.words[3] && !q.words[5], "owner %u", q.words[0]);
    SAY(q.words[2] == 0x30 || q.words[2] == 0x32, "opcode %x is not a reading", q.words[2]);
    const Property p{q.words[2], q.words[4]};
    asked.push_back(p);
    uint8_t answer[24];
    const auto known = firmware.find(p);
    const uint32_t w[] = {32778, 1, p.first, p.second, known == firmware.end() ? 0u : uint32_t(known->second), known == firmware.end()};
    for (int i = 0; i < 6; ++i) put(answer + 4 * i, w[i]);
    uint8_t other[24];
    memcpy(other, answer, 24); put(other + 12, p.second + 1); q.receive(sample, other, 24);
    memcpy(other, answer, 24); put(other, 32779); q.receive(sample, other, 24);
    q.receive(sample, answer, 23);
    SAY(!q.answered, "a foreign answer was taken");
    q.receive(sample, answer, 24);
    SAY(q.answered, "no answer");
    if (f == Usb) rounds.known(sample);
  }
}
static bool was(uint32_t opcode, uint32_t number) { for (auto &p : asked) if (p == Property{opcode, number}) return true; return false; }

int main() {
  constexpr uint32_t Battery = 0x30, Cable = 0x32;
  firmware = {{{Battery, 0}, 2}, {{Battery, 2}, 1}, {{Battery, 4}, 8049}, {{Battery, 7}, 4150000}, {{Battery, 9}, -450000}, {{Battery, 12}, 2930},
              {{Battery, 14}, 3700000}, {{Battery, 15}, 212}, {{Battery, 16}, 4700000}, {{Battery, 17}, 4400000}, {{Battery, 19}, 3000}, {{Battery, 20}, 30000},
              {{Cable, 0}, 0}, {{Cable, 1}, 0}, {{Cable, 3}, 0}, {{Cable, 4}, 3000000}, {{Cable, 5}, 2000000}, {{Cable, 7}, 6}};
  round();
  SAY(sample.complete() && sample.percent() == 80 && sample.ma() == -450 && sample.temp(), "%d", sample.percent());
  SAY(sample.minutes() == 500 && was(Battery, 20) && !was(Battery, 19), "%d", sample.minutes());
  SAY(!was(Cable, 4) && !was(Cable, 5) && !was(Cable, 7), "a charger without a cable");
  SAY(sample.cycles() == 212 && sample.mah(Charge) == 3700 && sample.mah(ChargeFull) == 4400 && sample.mah(ChargeDesign) == 4700, "%d", sample.cycles());
  unsigned times = 0, slow = 0;
  for (int i = 1; i < 121; ++i) { round(); times += was(Battery, 20); slow += was(Battery, 15); SAY(asked.size() >= 9 && sample.cycles() == 212, "%zu", asked.size()); }
  SAY(times == 10 && slow == 1, "times %u, cycles %u", times, slow);   // rounds 12, 24 ... 120, and 120

  firmware[{Cable, 0}] = 1; firmware[{Cable, 1}] = 9000000; firmware[{Cable, 3}] = 1500000; firmware[{Battery, 0}] = 1; firmware[{Battery, 9}] = 2100000;
  round();
  SAY(sample.minutes() == 50 && was(Battery, 19) && !was(Battery, 20), "%d", sample.minutes());
  SAY(sample.adapterMa() == 2000 && sample.adapterMv() == 9000 && sample.family() == 0xe000400au, "%d mA %d mV %x", sample.adapterMa(), sample.adapterMv(), sample.family());
  round();
  SAY(asked.size() == 9 && sample.minutes() == 50 && sample.adapterMa() == 2000, "%zu", asked.size());
  firmware[{Battery, 0}] = 4;
  round();
  SAY(sample.minutes() == 0, "a full battery: %d", sample.minutes());
  firmware[{Battery, 0}] = 2; firmware[{Cable, 0}] = 0; firmware.erase({Battery, 20});
  round();
  SAY(sample.minutes() == -1 && !sample.adapterMa() && sample.family() == 0xe0004007u, "the old cable is still there: %d %d", sample.minutes(), sample.adapterMa());
  for (int32_t none : {0, -1, 65535 * 60, 0x7fffffff}) {
    firmware[{Battery, 20}] = none; firmware[{Cable, 0}] ^= 1; round(); firmware[{Cable, 0}] ^= 1; round();
    SAY(sample.minutes() == -1, "%d s became %d min", none, sample.minutes());
  }
  firmware[{Battery, 20}] = 6000; firmware[{Cable, 0}] = 1; round(); firmware[{Cable, 0}] = 0; round();
  SAY(sample.minutes() == 100, "%d", sample.minutes());
  firmware.erase({Battery, 20});
  for (int i = 0; i < 12; ++i) round();
  SAY(sample.minutes() == -1, "a time that the gauge has taken back: %d", sample.minutes());
  firmware.erase({Battery, 12}); firmware.erase({Battery, 15}); firmware.erase({Battery, 17});
  Round fresh{}; rounds = fresh; sample = {};
  round();
  SAY(sample.complete() && !sample.temp() && !sample.cycles() && !sample.mah(ChargeFull), "refused readings");
  if (!wrong) puts("times, charger, capacity and cycles, asked when they are due");
  return wrong != 0;
}
