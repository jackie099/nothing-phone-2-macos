// SPDX-License-Identifier: BSD-2-Clause-Patent
// The microphone's part of the ADSP worker, included by Audio.h. The worker owns the link and the DSP's page table. It answers the
// requests in PongMicLink.h, sends the empty sound buffers and takes them back. Without a run it does nothing at all.
namespace Mic {
static mic_link state;
static uint64_t ns(){
    uint64_t t;
    absolutetime_to_nanoseconds(mach_absolute_time(),&t);
    return t;
}
static bool hot(){return MIC_GET(state.hot);}
static bool waiting;    // for the channel or for room on the link: tick() again soon
static void online(bool on){
    MIC_SET(state.knock,&knock);
    mic_link_online(&state,on);
    if(!on && state.sound.ring)MIC_SET(state.sound.ring->online,0u);
}
static void closed(){if(hot())MIC_SET(state.lost,1u);}
static bool receive(const uint8_t *p,uint32_t n){return mic_link_receive(&state,p,n,ns());}
static bool attach(){
    auto p=Dma::micMemory();
    if(!p)return false;
    Dma::clean(p);
    state.memory=static_cast<const int16_t *>(p);
    return Dma::enter(Dma::ForMic);
}
static bool detach(){
    const bool ok=Dma::leave(Dma::ForMic);
    auto p=Dma::micMemory();
    if(p && !(Dma::users&Dma::ForMic)){ // no sound stays behind
        bzero(p,Dma::CpuPage);
        Dma::clean(p);
    }
    return ok;
}
static void tick(QcomGlinkChannel *channel){
    waiting=false;
    if(!hot()||!channel)return;
    if(const unsigned job=mic_link_job(&state))mic_link_did(&state,job==MicAttach?attach():detach());
    if(!channel->up){
        waiting=true;
        if(channel->open_sent==2)channel->open_sent=0; // as Audio::setup: do not wait for the DSP to open it
        return;
    }
    static uint8_t packet[GPR_MAX_PACKET];
    while(const uint32_t n=mic_link_next(&state,packet)){
        const int r=qcom_glink_send(&link,channel,packet,n);
        if(r==QcomGlinkAgain){waiting=true;return;}
        mic_link_sent(&state,!r);
        if(r)return;
    }
}
}
