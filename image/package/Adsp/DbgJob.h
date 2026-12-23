// SPDX-License-Identifier: BSD-2-Clause-Patent
// A single serialized caller and a single device worker. Nothing points
// into sysctl storage after cancellation. Only the worker touches the link.
struct DbgJob {
    enum {Idle,Queued,Running,Done,Abandoned};
    unsigned state,in[128],n,out[1024],used;
    uint64_t until;
    int error;
    void (*ring)()=nullptr; // wakes the worker, if it sleeps
    unsigned get(){return __atomic_load_n(&state,__ATOMIC_ACQUIRE);}
    void put(unsigned v){__atomic_store_n(&state,v,__ATOMIC_RELEASE);}
    bool change(unsigned a,unsigned b){
        return __atomic_compare_exchange_n(&state,&a,b,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
    }
    bool claim(){return get()==Queued && change(Queued,Running);}
    void finish(int result){
        error=result;
        if(!change(Running,Done))put(Idle); // caller abandoned
    }
    int request(const unsigned *packet,unsigned words,unsigned timeout,
                unsigned *reply,unsigned &count,uint64_t (*now)()){
        count=0;
        if(get()!=Idle)return EBUSY;
        n=words;
        memcpy(in,packet,4*n);
        used=0;
        until=now()+timeout;
        const uint64_t limit=until+10;
        put(Queued);
        if(ring)ring();
        while(get()!=Done){
            if(now()>=limit){
                if(change(Queued,Idle) || change(Running,Abandoned))return ETIMEDOUT;
                continue; // Done won the race
            }
            IOSleep(1);
        }
        count=used;
        memcpy(reply,out,4*count);
        int result=error;
        put(Idle);
        return result;
    }
};
