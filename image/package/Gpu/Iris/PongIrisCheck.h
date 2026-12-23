// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by PongIrisCore.c. Operations 10 and 11: the streams of PongIrisServe.h with the uploaded clip, before any program gets
// them. Pictures come in the order of decoding while the clip's numbers are in the order of display, so each is looked up.
static struct player {
    unsigned id, part; bool open, damaged, began;       // began: a picture of this round has come
    uint32_t fed, end;                  // units from the start of the clip, and where it stops
    uint64_t tag, newest;               // of this round's first unit, and of the newest picture
    uint32_t place, shown;              // of the last picture in the order of display
    uint8_t seen[IRIS_CLIP_UNITS];
} players[2];

static bool play_open(struct iris_state *c,struct player *p,unsigned part)
{
    const struct iris_kind k={clip.head.codec,clip.head.width,clip.head.height,clip.head.ten_bit!=0};
    memset(p,0,sizeof *p);
    p->part=part;
    p->end=clip.head.units;
    const uint64_t from=iris_hw_ns();
    const int e=iris_stream_open(c,&k,&p->id);
    if (e) return stop(c,"a stream did not open",IrisWindows,0,(uint32_t)e,engine.last_error);
    const uint32_t us=(uint32_t)((iris_hw_ns()-from)/1000);
    if (us>c->check.open_us) c->check.open_us=us;
    c->check.taken=memory.count;
    p->open=true;
    return true;
}
static bool play_close(struct iris_state *c,struct player *p)
{
    if (!p->open) return true;
    const uint64_t from=iris_hw_ns();
    p->open=false;
    if (!iris_stream_close(c,p->id)) return false;
    const uint32_t us=(uint32_t)((iris_hw_ns()-from)/1000);
    if (us>c->check.close_us) c->check.close_us=us;
    return true;
}
static void play_look(struct iris_state *c,struct player *p,const struct iris_picture *q)
{
    const uint32_t deep=q->ten_bit ? 2 : 1,n=clip.head.frames;
    const bool old=q->tag<p->tag;                               // of the round before play_again
    const unsigned part=p->part-old;
    p->shown++;
    c->check.part_of[part].pictures++;
    if (q->broken) c->check.part_of[part].broken++;
    if (p->shown>1 && q->tag<=p->newest) c->check.part_of[part].late++;
    else p->newest=q->tag;
    if (q->width!=clip.head.width || q->height!=clip.head.height) {c->check.part_of[part].strange++;return;}
    const uint32_t crc=rows(rows(0,q->luma,q->stride,q->width*deep,q->height),q->chroma,q->stride,q->width*deep,q->height/2);
    for (uint32_t k=0;k<n;k++) {
        const uint32_t i=(p->place+n-4%n+k)%n;                  // close to the last one, usually
        if (clip.crc[i]!=crc) continue;
        if ((old || p->began) && i<p->place) c->check.reordered=true;
        p->place=i;
        if (old) {c->check.part_of[part].right++;return;}
        p->began=true;
        if (p->seen[i]) c->check.part_of[part].twice++;
        else c->check.part_of[part].right++;
        p->seen[i]=1;
        return;
    }
    c->check.part_of[part].strange++;
}
// One round of one player. false: c->bad, or a sound stream has failed.
static bool play(struct iris_state *c,struct player *p,bool *moved)
{
    uint32_t room=0,error=0;
    uint8_t *to;
    if (!p->open) return true;
    if (iris_stream_failed(p->id,&error)) {
        c->check.stream_error=error;
        if (!p->damaged) return stop(c,"a sound stream failed",IrisWindows,0,error,p->fed);
        *moved=true;
        return play_close(c,p);
    }
    while (p->fed<p->end && (to=iris_stream_room(p->id,&room))) {
        const struct iris_unit *u=&clip.unit[p->fed];
        if (u->bytes>room) return stop(c,"an access unit is too large",IrisWindows,0,u->bytes,room);
        memcpy(to,clip.data+u->offset,u->bytes);
        // Wrong bits in the middle of every fifth unit, and one that is cut off. The headers stay whole for the most part.
        if (p->damaged && p->fed%5==4) for (uint32_t i=u->bytes/3;i<u->bytes;i+=97) to[i]^=(uint8_t)(0x5a+p->fed);
        if (!iris_stream_feed(c,p->id,p->damaged && p->fed%11==7 ? u->bytes/2+1 : u->bytes,p->tag+p->fed)) break;
        p->fed++;
        *moved=true;
    }
    struct iris_picture q;
    while (iris_stream_picture(c,p->id,&q)) {
        play_look(c,p,&q);
        iris_stream_give(c,p->id,q.index);
        *moved=true;
    }
    return !c->bad;
}
static bool play_pause(struct iris_state *c,uint64_t *since,bool moved,unsigned ms)     // false: nothing has moved for so long
{
    if (moved) *since=iris_hw_ns();
    else iris_hw_ms(1);
    return iris_hw_ns()-*since<ms*1000000ull;
}
static void play_again(struct player *p,unsigned part,uint32_t end)       // from the first unit
{
    p->tag+=p->fed;
    p->fed=0;p->end=end;p->part=part;p->began=false;
    memset(p->seen,0,sizeof p->seen);
}
static uint32_t done(const struct player *p) {uint32_t n=0;for (uint32_t i=0;i<clip.head.frames;i++) n+=p->seen[i];return n;}
// Both players until `a` has all it was fed. With `drain` what is still inside is asked for, and the stream can go on afterwards.
static bool play_out(struct iris_state *c,struct player *a,struct player *b,uint32_t want,bool drain)
{
    uint64_t since=iris_hw_ns();
    bool finishing=false;
    for (;;) {
        bool moved=false;
        if (!iris_serve_round(c) || !play(c,a,&moved) || !play(c,b,&moved)) return false;
        if (!a->open) return true;                              // damaged, and given up
        if (a->fed==a->end && (drain ? finishing && iris_stream_finished(c,a->id) : done(a)>=want)) return true;
        if (__atomic_load_n(&stop_wanted,__ATOMIC_ACQUIRE)) return stop(c,"stopped",IrisWindows,0,0,0);
        const bool alive=play_pause(c,&since,moved,drain && !finishing ? 200 : a->damaged ? 500 : 2000);
        if (alive) continue;
        if (a->damaged) return true;
        if (!drain || finishing || a->fed<a->end) return stop(c,"no progress",IrisWindows,a->part,done(a),want);
        if (!iris_stream_finish(c,a->id)) return stop(c,"the end was not taken",IrisWindows,a->part,0,0);
        finishing=true;
        since=iris_hw_ns();
    }
}
static bool part(struct iris_state *c,unsigned n,const char *name)
{
    c->check.part=n+1;
    c->check.name=name;
    return phase(c,name,true);
}
static bool check(struct iris_state *c)
{
    struct player *a=&players[0],*b=&players[1];
    const uint32_t all=clip.head.frames,units=clip.head.units;
    memset(&c->check,0,sizeof c->check);
    memset(players,0,sizeof players);
    bool ok;
    if (c->op==IrisOpDamage) {
        ok=part(c,0,"damaged and sound") && play_open(c,a,0) && play_open(c,b,1);
        a->damaged=true;
        ok=ok && play_out(c,b,a,all,false) && play_out(c,a,b,all,false) && play_close(c,a) && play_close(c,b);
        ok=ok && part(c,2,"sound again") && play_open(c,b,2) && play_out(c,b,a,all,false) && play_close(c,b);
        if (ok && (c->check.part_of[1].right!=all || c->check.part_of[2].right!=all || c->check.part_of[1].strange || c->check.part_of[2].strange))
            ok=stop(c,"the damaged stream changed another one",IrisWindows,0,c->check.part_of[1].right,all);
    } else {
        ok=part(c,0,"one stream") && play_open(c,a,0) && play_out(c,a,b,all,false) && play_close(c,a);
        // The second one leaves in the middle, with its pictures still inside.
        ok=ok && part(c,1,"two at once") && play_open(c,a,1) && play_open(c,b,2);
        b->end=units/2;
        while (ok && b->fed<b->end) {bool moved=false;ok=iris_serve_round(c) && play(c,a,&moved) && play(c,b,&moved);if (!moved) iris_hw_ms(1);}
        ok=ok && play_close(c,b) && play_out(c,a,b,all,false) && play_close(c,a);
        // Somebody jumps back: the first unit comes again in the same stream, behind the middle one, as each later key frame of a film does.
        ok=ok && part(c,3,"from the start again") && play_open(c,a,3);
        a->end=units/2;
        while (ok && a->fed<a->end) {bool moved=false;ok=iris_serve_round(c) && play(c,a,&moved);if (!moved) iris_hw_ms(1);}
        play_again(a,4,units/2);
        // And with an end in between, which hands out what is inside.
        ok=ok && part(c,4,"again without an end") && play_out(c,a,b,0,true);
        play_again(a,5,units);
        ok=ok && part(c,5,"again after an end") && play_out(c,a,b,all,false) && play_close(c,a);
        // Memory comes and goes.
        ok=ok && part(c,6,"open and close");
        for (unsigned n=0;ok && n<6;n++) ok=play_open(c,a,6) && (n&1 || play_open(c,b,6)) && play_close(c,a) && play_close(c,b);
        ok=ok && play_open(c,a,6) && play_out(c,a,b,all,false) && play_close(c,a);
        for (unsigned i=0;ok && i<IRIS_PARTS;i++) {
            const bool half=i==3 || i==4;
            const uint32_t want=i==2 || (half && all!=units) ? c->check.part_of[i].right : half ? units/2 : all;
            if (c->check.part_of[i].right!=want || c->check.part_of[i].strange || c->check.part_of[i].twice)
                ok=stop(c,"pictures differ from the software decoder's",IrisWindows,i+1,c->check.part_of[i].right,want);
        }
    }
    c->check.decode_order=true;
    for (unsigned i=c->op==IrisOpDamage;i<IRIS_PARTS;i++) c->check.decode_order&=!c->check.part_of[i].late;
    if (ok && !c->check.decode_order) ok=stop(c,"pictures leave in the order of display",IrisWindows,0,0,0);
    c->check.given=c->unmaps;
    return ok && !c->bad;
}
