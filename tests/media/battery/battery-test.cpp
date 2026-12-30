// SPDX-License-Identifier: BSD-2-Clause-Patent
// Battery.h against a made-up charger firmware: which question goes out when, what is made of the answers, and that no answer of one cable is
// taken for another one's. The numbers of the properties are those of qti_battery_charger.c.
#include <array>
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
              {{Battery, 14}, 3700000}, {{Battery, 15}, 212}, {{Battery, 16}, 4700000}, {{Battery, 17}, 4400000}, {{Battery, 11}, 9000000}, {{Battery, 19}, 3000}, {{Battery, 20}, 30000},
              {{Cable, 0}, 0}, {{Cable, 1}, 0}, {{Cable, 3}, 0}, {{Cable, 4}, 3000000}, {{Cable, 5}, 2000000}, {{Cable, 7}, 6}, {{Cable, 16}, 9000}};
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

  // Health, as UniXNU-sheng judges it (ShengBattmgr.c): worse than 80 % of the design capacity, or a bad word from the gauge.
  firmware[{Battery, 0}] = 2; firmware[{Battery, 17}] = 4400000; firmware[{Battery, 1}] = 1; firmware[{Battery, 5}] = 94;
  rounds = fresh; sample = {}; round();
  SAY(was(Battery, 1) && was(Battery, 5) && sample.good() && sample.left() == 94, "%d %%", sample.left());
  round();
  SAY(!was(Battery, 1) && !was(Battery, 5) && sample.good() && sample.left() == 94, "health asked every time");
  for (int32_t bad : {2, 3, 4, 5, 7, 79}) { sample.value[Health] = bad == 79 ? 1 : bad; sample.value[Life] = bad == 79 ? 79 : 100; SAY(!sample.good(), "%d", bad); }
  for (int32_t fine : {0, 1, 11, 12}) { sample.value[Health] = fine; sample.value[Life] = 80; SAY(sample.good(), "%d", fine); }
  sample.value[Life] = 0; SAY(sample.left() == 94 && sample.good(), "4400 of 4700 mAh are %d %%", sample.left());
  sample.valid &= ~(1u << Life | 1u << ChargeFull); SAY(!sample.left() && sample.good(), "an unknown battery is no bad one");

  // The two levels at which macOS warns and acts, never with a cable. The gauge counts hundredths of a percent.
  const struct {int32_t capacity, cable; bool low, empty;} levels[] = {{1050, 0, false, false}, {1049, 0, true, false}, {250, 0, true, false}, {249, 0, true, true},
      {0, 0, true, true}, {1049, 1, false, false}, {0, 1, false, false}};
  for (const auto &l : levels) {
    Sample at = sample;
    at.value[Capacity] = l.capacity; at.value[Usb] = l.cable;
    SAY(at.low() == l.low && at.empty() == l.empty, "%d, cable %d", l.capacity, l.cable);
  }

  // Is a cable plugged in? The USB port rests only when there is none for certain (Usb/PongUsbRest.h).
  const struct {bool online, asked; int32_t is, volt; int cable;} plugs[] = {{true, true, 1, 0, 1}, {true, false, 1, 0, 1}, {true, true, 0, 4840000, 1},
      {true, true, 0, 2000000, 1}, {true, true, 0, 1999999, 0}, {true, true, 0, 0, 0}, {true, false, 0, 0, -1}, {true, true, 0, -5, -1}, {false, true, 0, 0, -1}, {false, true, 1, 5000000, -1}};
  for (const auto &p : plugs) {
    Sample at = sample;
    at.valid = (at.valid & ~(1u << Usb | 1u << UsbVoltage)) | unsigned(p.online) << Usb | unsigned(p.asked) << UsbVoltage;
    at.value[Usb] = p.is; at.value[UsbVoltage] = p.volt;
    SAY(at.cable() == p.cable, "online %d (%d), %d uV (%d): %d", p.is, p.online, p.volt, p.asked, at.cable());
  }

  // Nothing from the cable for a while: it always ends.
  {
    const auto set = [](Pause &p, bool answer, uint32_t refusal) {
      Query q; Sample before = sample; uint8_t reply[24];
      const bool pause = !p.paused;
      q.supply(!pause); q.pending = true;
      SAY(q.words[0] == 32778 && q.words[1] == 1 && q.words[2] == 0x33 && !q.words[3] && q.words[4] == 15 && q.words[5] == !pause, "%x %u", q.words[2], q.words[5]);
      const uint32_t w[] = {32778, 1, 0x33, 15, q.words[5], refusal};
      for (int i = 0; i < 6; ++i) put(reply + 4 * i, w[i]);
      if (answer) q.receive(sample, reply, 24);
      SAY(!memcmp(&before, &sample, sizeof sample), "the switch is no reading");
      p.done(pause, q.answered && q.agreed);
    };
    Pause p{};
    SAY(!p.due(0), "by itself"); p.until = 5000; SAY(p.due(0) && !p.due(5000), "asked");
    set(p, true, 0); SAY(p.paused && !p.due(4999) && p.due(5000) && !p.refused, "paused");
    set(p, false, 0); SAY(p.paused && p.due(6000) && p.refused == 1, "no answer: until it works");
    set(p, true, 3); SAY(p.paused && p.due(7000), "refused: until it works");
    set(p, true, 0); SAY(!p.paused && !p.due(8000), "on again");
    p.until = 9000; set(p, true, 1); SAY(!p.paused && !p.due(8000), "one try only");
    p.until = 9000; set(p, true, 0); p.until = 0; SAY(p.due(8000), "ended early");
    Round r{}; r.number = 1; SAY(!r.asks(Charge), "charge"); r.measuring = true; SAY(r.asks(Charge) && !r.asks(ChargeFull), "measuring");
  }

  // Charging ends at the wanted percentage and comes back two lower. The current is never more than the firmware's own most.
  {
    Sample s = sample;
    s.valid |= 1u << RateMost; s.value[RateMost] = 9000000; s.value[Usb] = 1; s.value[Status] = 1;
    Hold h{}; Query q; uint64_t now = 1000; unsigned set = 0; int32_t charge = 7000, limit = 9000; bool deaf = false, refuses = false;
    const auto step = [&] {                             // five seconds: the DSP charges or the phone uses the battery
      now += 5000;
      if (!h.due(s, now)) return;
      const int32_t rate = h.rate(s);
      q.rate(rate); q.pending = true; ++set;
      SAY(q.rates() && q.words[0] == 32778 && q.words[1] == 1 && q.words[2] == 0x33 && !q.words[3] && q.words[4] == 16 && (rate == 0 || rate == 9000), "%d", rate);
      uint8_t reply[24]; const uint32_t w[] = {32778, 1, 0x33, 16, q.words[5], refuses};
      for (int i = 0; i < 6; ++i) put(reply + 4 * i, w[i]);
      const Sample before = s;
      if (!deaf) q.receive(s, reply, 24);
      SAY(!memcmp(&before, &s, sizeof s), "no reading");
      h.done(rate, q.answered && q.agreed, now);
      if (!deaf && !refuses) limit = rate;
    };
    const auto live = [&](int steps, int low, int high) {
      for (int i = 0; i < steps; ++i) { charge += !s.value[Usb] ? -10 : limit ? 10 : -1; if (charge > 10000) charge = 10000; s.value[Capacity] = charge; step(); SAY(s.percent() >= low && s.percent() <= high, "%d%%", s.percent()); }
    };
    live(400, 70, 100); SAY(!set && s.percent() == 100, "touched without a limit");
    charge = 7000; h.percent = 80; live(3000, 70, 80); SAY(set > 2 && limit == (h.held ? 0 : 9000), "%u", set);
    charge = 7900; live(200, 78, 80); SAY(h.held && !limit, "held");
    set = 0; charge = 8000; live(120, 78, 80); SAY(set == 1, "said %u times in ten minutes", set);
    s.value[Usb] = 0; live(1, 70, 80); SAY(!h.held && limit == 9000, "nothing stays behind without a cable");
    s.value[Usb] = 1; charge = 9000; live(2, 89, 90); SAY(h.held, "above it"); h.percent = 95; live(2, 89, 91); SAY(!h.held && limit == 9000, "a higher one");
    h.percent = 80; refuses = true; set = 0; live(24, 89, 95); SAY(set >= 2 && set <= 3 && !h.held, "refused: %u tries in two minutes", set); refuses = false; live(13, 89, 95); SAY(h.held && !h.refused, "then taken");
    h.percent = 0; deaf = true; live(14, 88, 95); SAY(h.held && h.refused >= 1, "no answer"); deaf = false; live(13, 88, 95); SAY(!h.held && limit == 9000, "until it works");
    // A full one is used down to the limit first, once; after that the cable feeds the phone.
    h = Hold{}; h.percent = 80; Pause p{}; charge = 10000; unsigned turned = 0;
    for (int i = 0; i < 4000; ++i) {
      charge -= p.paused ? 10 : 0; s.value[Capacity] = charge;
      if (p.due(now, h.drains(s, p.paused))) {++turned; p.done(!p.paused, true);}
      SAY(s.percent() >= 80 && p.paused == (i < 195 || s.percent() > 80), "%d%% in step %d", s.percent(), i);
    }
    SAY(turned == 2 && s.percent() == 80, "%u times", turned);
    for (int over : {81, 82}) { s.value[Capacity] = over * 100; SAY(!h.drains(s, false) && h.drains(s, true), "%d", over); }
    s.value[Capacity] = 9000; s.value[Usb] = 0; SAY(!h.drains(s, true), "without a cable"); s.value[Usb] = 1; h.percent = 0; SAY(!h.drains(s, true), "without a limit");
    h.percent = 80; p = Pause{}; p.done(true, false); SAY(!p.due(now, h.drains(s, false)), "refused: not again"); p.paused = true; h.percent = 0; SAY(p.due(now, h.drains(s, true)), "always back");
    for (int32_t bad : {0, 499999, 20000001, -1}) { s.value[RateMost] = bad; Hold n{}; n.percent = 80; SAY(!n.due(s, now), "%d is no current to come back to", bad); }
    s.value[RateMost] = 9000000; s.valid &= ~(1u << RateMost); Hold n{}; n.percent = 80; SAY(!n.due(s, now), "unknown");
  }

  for (const auto &l : {std::array<unsigned, 3>{0, 0, 0}, {80, 0, 80}, {0, 85, 85}, {80, 85, 80}, {90, 85, 85}, {100, 85, 85}, {80, 100, 80}, {100, 100, 0}, {100, 0, 0}})
    SAY(lowerLimit(l[0], l[1]) == l[2], "%u and %u: %u", l[0], l[1], lowerLimit(l[0], l[1]));

  // macOS hears at once what a person sees, the rest once a minute.
  Report report{};
  SAY(report.due(sample, 1000), "the first one");
  unsigned told = 0;
  for (uint64_t t = 6000; t <= 121000; t += 5000) { sample.value[Voltage] += 1000; sample.value[Current] -= 1000; told += report.due(sample, t); }
  SAY(told == 2, "%u reports in two minutes", told);
  const auto change = [&](unsigned f, int32_t v) { sample.value[f] = v; return report.due(sample, 122000) && !report.due(sample, 122001); };
  SAY(change(Usb, 1) && change(Usb, 0), "cable");
  SAY(change(Status, 1) && change(Status, 4), "charging");
  SAY(change(Capacity, 7949) && !change(Capacity, 7950 - 40), "percent");
  SAY(change(Health, 5), "health");
  SAY(report.due(sample, 122000, true) && !report.due(sample, 122001, true), "held");
  if (!wrong) puts("times, charger, capacity, cycles and health, asked and told when they are due");
  return wrong != 0;
}
