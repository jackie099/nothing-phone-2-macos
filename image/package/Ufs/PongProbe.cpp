// board/package/Ufs/PongProbe.cpp in the md0 build ONLY. Call once after vfsinit().
#include "PongTransport.inc"
#include "PmosInspect.h"

extern "C" void pong_probe_after_vfs(void) {
    unsigned step=0;
    if (!PE_parse_boot_argn("pong-ufs-step",&step,sizeof(step)) || !step || step>5) return;
    if (!hostBringUp(step)) {
        IOLog("PONG probe stopped step=%u stage=%s ready=%u\n",step,gRootDiagnostic.stage,gHost.ready);
        return;
    }
    static uint8_t scratch[4096];
    auto readOne=[](uint64_t lba,uint8_t *p) {
        gRootDiagnostic.stage="pmos sample";
        if (hostRead4k(0,lba,1,p)!=kIOReturnSuccess) return transportFailure("sample I/O");
        return true;
    };
    bool ok=pmos::inspect(scratch,readOne,IOLog);
    IOLog("PONG sample ext-match=%u commands=%u last=%llu no media\n",
          ok,gRootDiagnostic.command,(unsigned long long)gRootDiagnostic.lba);
    gHost.ready=false;
}
