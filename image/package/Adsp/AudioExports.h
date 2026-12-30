// SPDX-License-Identifier: BSD-2-Clause-Patent
extern "C" unsigned pong_audio_value(void){return Audio::load(Audio::state);}
extern "C" int pong_audio_command(unsigned v){
    if(!v){
        Audio::save(Audio::cancel,1);
        Endpoint::offline();
        pong_ipcc_ring(PongIpccAdsp);
        return 0;
    }
    if(v>2)return EINVAL;
    if(Audio::load(Audio::cancel)||!Audio::load(Endpoint::awake))return ENXIO;
    unsigned expected=0;
    if(!__atomic_compare_exchange_n(&Audio::command,&expected,v,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return EBUSY;
    Audio::requestedAt=ms(); // published to the worker by the state transition
    expected=0;
    if(!__atomic_compare_exchange_n(&Audio::state,&expected,1u,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return ENXIO;
    pong_ipcc_ring(PongIpccAdsp);
    return 0;
}
extern "C" unsigned pong_speaker_turn(void){return Audio::load(Audio::speakerTurn);}
extern "C" void pong_speaker_set_turn(unsigned v){Audio::save(Audio::speakerTurn,v);}
extern "C" void pong_audio_detail(char *out,unsigned n){
    using namespace Audio;
    pong_ipcc_count bell;
    pong_ipcc_counts(PongIpccAdsp,&bell);
    snprintf(out,n,"state=%u mode=%u phase=%u error=%u done=%u amp11=0x%x clocks=0x%x stop=%u "
        "ready=%u awake=%u client=%u opens=%u maps=%u io=%u starts=%u stops=%u cycles=%u "
        "writes=%u volume=%u mute=%u queued=%u peak=%u short=%u over=%u switched=%u "
        "put=%u inputPeak=%u written=%u nz=%u ack=%u close=%u recordDrops=%u bells=%u/%s late=%u ear=%u turn=%u behind=%d slack=%u",
        pong_audio_value(),load(command),load(where),load(fault),load(done),load(ampWord),load(clockWord),load(cancel),
        load(Endpoint::available),load(Endpoint::awake),load(Endpoint::clients),load(Endpoint::opens),
        load(Endpoint::maps),load(Endpoint::playing),load(Endpoint::starts),load(Endpoint::stops),load(PCM::starts),
        load(PCM::callbacks),load(PCM::volume),load(PCM::muted),load(PCM::queued),load(peak),
        load(PCM::under),load(PCM::over),load(PCM::switched),
        load(PCM::put),load(PCM::inputPeak),load(written),load(nonzero),load(completed),
        load(closeStep),load(recordDrops),bell.heard,bell.trusted?"sleeps":"polls",bell.late,
        Speaker::both,load(speakerTurn),__atomic_load_n(&PCM::behind,__ATOMIC_RELAXED),PCM::slackUs);
}
// The stream slot of a withdrawn route, which looks free but is reused by the next sound. Zero without one.
// Read and written under the route lease.
extern "C" unsigned pong_audio_route_slot(void){return Audio::Dma::parked?Audio::Dma::slot:0;}
