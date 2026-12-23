// SPDX-License-Identifier: BSD-2-Clause-Patent
// Dispatcher only. Short up/down flaps consume the same budget as failures.
struct Retry {
 unsigned count;
 uint64_t due,upSince;
 void connected(uint64_t t){due=0;upSince=t;}
 unsigned failed(uint64_t t){
  static constexpr unsigned seconds[]={5,15,30,60,120};
  if(upSince&&t-upSince>=120000)count=0;
  upSince=due=0;
  if(count>=sizeof seconds/sizeof seconds[0])return 0;
  unsigned delay=seconds[count++];
  due=t+delay*1000;
  return delay;
 }
};
