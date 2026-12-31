// What the radio gets of what waits at macOS (ScanNet.cpp): urgent ones first, no more than it finishes in 20 ms, the end of the limit when it
// finishes nothing, a lost link. macOS's queues and the radio are made up.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <deque>
#include <sys/types.h>
struct Mbuf {unsigned kind,number;size_t len;Mbuf *next;};typedef Mbuf *mbuf_t;
enum {MBUF_TC_BE,MBUF_TC_BK,MBUF_TC_VI,MBUF_TC_VO,MBUF_DONTWAIT=1};
static unsigned checks,living,radioHas,said,failing,flushes;static uint64_t clockNs=1000000000;static std::deque<Mbuf *> waiting[4];static std::deque<unsigned> sent;
#define CHECK(c,...) do{checks++;if(!(c)){printf("FAIL %s:%d: ",__func__,__LINE__);printf(__VA_ARGS__);printf("\n");exit(1);}}while(0)
#define IOLog(...) ((void)0)
static uint64_t mach_absolute_time(){return clockNs;}static void absolutetime_to_nanoseconds(uint64_t t,uint64_t *n){*n=t;}
static size_t mbuf_pkthdr_len(mbuf_t m){return m->len;}static mbuf_t mbuf_nextpkt(mbuf_t m){return m->next;}static void mbuf_setnextpkt(mbuf_t m,mbuf_t n){m->next=n;}
static void mbuf_freem(mbuf_t m){CHECK(!m->next,"a list, not a packet");living--;delete m;}
static int mbuf_copydata(mbuf_t m,size_t,size_t n,void *p){memset(p,0,n);if(n>=24)memcpy((char *)p+20,&m->number,4);return 0;}
static char space[2048];static int mbuf_allocpacket(int,size_t n,unsigned *,mbuf_t *m){living++;*m=new Mbuf{0,0,n,nullptr};return 0;}static void *mbuf_data(mbuf_t){return space;}
static int mbuf_setdata(mbuf_t,void *,size_t){return 0;}static void mbuf_pkthdr_setlen(mbuf_t,size_t){}
extern "C" {unsigned nw_wifi_data_acked,nw_wifi_data_unacked;void pong_wifi_kick(void){}int pong_wifi_port(const uint8_t *){return 0;}bool pong_wifi_carrier(bool){return true;}
bool pong_wifi_input(mbuf_t m,unsigned){mbuf_freem(m);return true;}void pong_wifi_sent(const uint8_t *,size_t){}unsigned nw_wifi_in_flight(void){return radioHas;}void nw_wifi_kind(unsigned k){said=k;}
int nw_wifi_tx(const uint8_t *p,size_t){unsigned n;memcpy(&n,p+20,4);if(failing)return -1;sent.push_back(n<<2|said);radioHas++;return 0;}
mbuf_t pong_wifi_take(unsigned kind,unsigned most){CHECK(kind<4&&most&&most<=64,"asks for %u",most);mbuf_t first=nullptr,*at=&first;auto &q=waiting[kind];while(most--&&!q.empty()){*at=q.front();at=&q.front()->next;q.pop_front();}return first;}
void pong_wifi_flush(void){flushes++;for(auto &q:waiting)while(!q.empty()){mbuf_freem(q.front());q.pop_front();}}}
#include "ScanNet.inc"
static void put(unsigned kind,unsigned number,size_t len=600){living++;waiting[kind].push_back(new Mbuf{kind,number,len,nullptr});}
static unsigned got(){CHECK(!sent.empty(),"nothing came");unsigned v=sent.front();sent.pop_front();return v;}
static void idle(){pong_wifi_flush();clockNs+=1000000000;radioHas=0;CHECK(!pong_wifi_drain(),"nothing to do");sent.clear();}
// Milliseconds of a radio that finishes so many each, with one kind always waiting, or a second one too. How many of each went out, the most it had.
static unsigned out[4],peak;
static void run(unsigned ms,unsigned each,unsigned kind,int second=-1){memset(out,0,sizeof out);peak=0;
 while(ms--){while(waiting[kind].size()<600)put(kind,1);while(second>=0&&waiting[second].size()<600)put(second,2);
  for(int turn=0;turn<20;turn++)if(!pong_wifi_drain())break;for(unsigned v:sent)out[v&3]++;sent.clear();if(radioHas>peak)peak=radioHas;clockNs+=1000000;radioHas-=radioHas<each?radioHas:each;}}
int main(){
 static const uint8_t mac[6]={2};put(0,1);CHECK(!pong_wifi_drain()&&waiting[0].size()==1,"no interface yet");CHECK(!pong_wifi_en1(mac),"registered");
 CHECK(!pong_wifi_drain()&&waiting[0].empty()&&sent.empty(),"without a link nothing waits");pong_wifi_admin(true);put(0,1);const unsigned f=flushes;CHECK(!pong_wifi_link(true)&&flushes==f+1&&waiting[0].empty(),"nothing of the network before");
 for(unsigned i=0;i<12;i++)put(i&3,i);CHECK(!pong_wifi_drain()&&!pong_wifi_waits,"all of it");for(unsigned n:{3u,7u,11u,2u,6u,10u,0u,4u,8u,1u,5u,9u})CHECK(got()==(n<<2|(n&3)),"urgent ones first, each as its kind");
 // The room follows the radio: 20 ms of what it does, within its bounds
 idle();run(400,40,0);CHECK(pong_wifi_room>700&&pong_wifi_room<=800&&peak<=800,"fast: %u, had %u",pong_wifi_room,peak);CHECK(out[0]>=400*40&&out[0]<=400*40+800,"loses nothing: %u",out[0]);CHECK(pong_wifi_held,"counted");
 idle();run(400,10,0);CHECK(pong_wifi_room>180&&pong_wifi_room<=210,"slower: %u",pong_wifi_room);run(400,1,0);CHECK(pong_wifi_room==64&&out[0]>=400-210+64,"slow: %u, %u",pong_wifi_room,out[0]);
 run(600,40,0);CHECK(pong_wifi_room>700,"fast again: %u",pong_wifi_room);run(300,100,0);CHECK(pong_wifi_room==1024&&peak<=1024,"no more than the switch: %u, had %u",pong_wifi_room,peak);
 // Little traffic says nothing about the radio
 idle();const unsigned was=pong_wifi_room;for(int i=0;i<300;i++){put(0,1);pong_wifi_drain();clockNs+=1000000;radioHas=0;}CHECK(pong_wifi_room==was,"stays: %u",pong_wifi_room);
 // Under load: voice gets through at once, background gets a little, neither stops the usual
 idle();run(300,20,0,1);CHECK(out[1]>600&&out[0]>out[1]*6&&out[0]<out[1]*8,"usual %u, background %u",out[0],out[1]);for(int i=0;i<30;i++)pong_wifi_drain();CHECK(radioHas==pong_wifi_room,"full");put(3,77);sent.clear();pong_wifi_drain();CHECK(got()==(77u<<2|3),"voice does not wait");
 idle();run(300,20,2,0);CHECK(peak<=2*pong_wifi_room+64,"urgent ones have a limit too: %u of %u",peak,pong_wifi_room);
 // It finishes nothing: no limit after a quarter of a second, not before; and after a quiet time the limit counts from the start
 idle();idle();for(unsigned i=0;i<2000;i++)put(0,i);for(int i=0;i<40;i++)CHECK(pong_wifi_drain()&&pong_wifi_waits,"more");const unsigned full=pong_wifi_room;CHECK(sent.size()==full,"%zu given of %u",sent.size(),full);
 for(unsigned i=0;i<full;i++)CHECK(got()==i<<2,"in order");clockNs+=249000000;CHECK(pong_wifi_drain()&&sent.empty(),"not yet");clockNs+=2000000;pong_wifi_drain();CHECK(sent.size()==64&&got()==full<<2,"goes on: %zu",sent.size());sent.clear();
 radioHas--;clockNs+=1000000;CHECK(pong_wifi_drain()&&sent.empty(),"counts again");
 // No limit; what fails is counted, not kept; the end of a link
 idle();pong_wifi_flush();pong_wifi_most=0;radioHas=9000;for(unsigned i=0;i<128;i++)put(0,i);CHECK(pong_wifi_drain()&&pong_wifi_drain()&&sent.size()==128,"no limit");pong_wifi_most=1024;idle();
 failing=1;put(0,1);CHECK(!pong_wifi_drain()&&sent.empty(),"refused below");failing=0;put(0,1,1515);put(0,1,13);CHECK(!pong_wifi_drain()&&sent.empty(),"sizes");living++;CHECK(pong_wifi_output(new Mbuf{0,1,600,nullptr})==ENOBUFS&&sent.empty(),"nothing is pushed");
 for(unsigned i=0;i<300;i++)put(i&3,i);CHECK(!pong_wifi_link(false)&&sent.empty()&&!living,"%u left",living);uint8_t frame[1514]={};pong_wifi_rx(frame,600);CHECK(!living&&!rx,"closed");CHECK(!pong_wifi_link(true),"again");pong_wifi_rx(frame,600);pong_wifi_rx(frame,13);CHECK(!living&&rx==1,"received");
 printf("ok %u checks\n",checks);}
