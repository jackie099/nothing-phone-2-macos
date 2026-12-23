// SPDX-License-Identifier: BSD-2-Clause-Patent
// Inside PongUsb. Single touch producer, single USB consumer. No DMA
// buffers or hardware operations here. Only the USB worker owns EP3.
// No retries, even after an uncertain END. No overwrite while pending.
namespace TouchRecord {
enum State : unsigned { Empty, Ready, Sent, Uncertain };
static unsigned state;
static char record[128];
static unsigned length;
static bool inFlight; // USB worker only

static bool publish(const char *line, unsigned size) {
  unsigned old = __atomic_load_n(&state,__ATOMIC_ACQUIRE);
  if ((old!=Empty && old!=Sent) || !size || size>sizeof record-2) return false;
  record[0]='\n';
  memcpy(record+1,line,size);
  length=size+1;
  __atomic_store_n(&state,unsigned(Ready),__ATOMIC_RELEASE);
  pong_usbirq_ring();
  return true;
}
static bool sent() { return __atomic_load_n(&state,__ATOMIC_ACQUIRE)==Sent; }
static unsigned take(volatile uint8_t *out, unsigned packetSize) {
  if (inFlight || __atomic_load_n(&state,__ATOMIC_ACQUIRE)!=Ready) return 0;
  inFlight=true;
  unsigned n=length;
  for (unsigned i=0; i<n; ++i) out[i]=uint8_t(record[i]);
  if (!(n%packetSize)) out[n++]='\n';
  return n;
}
static bool finish(bool ok) {
  if (!inFlight) return false;
  inFlight=false;
  __atomic_store_n(&state,unsigned(ok?Sent:Uncertain),__ATOMIC_RELEASE);
  return true;
}
} // namespace TouchRecord
