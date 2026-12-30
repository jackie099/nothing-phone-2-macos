// SPDX-License-Identifier: BSD-2-Clause-Patent
// One physically contiguous block for PongTee.c, kept until the phone restarts; cached as all our memory, cleaned around each secure call.
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
extern "C" bool pong_tee_memory(uint32_t bytes,void **va,uint64_t *pa)
{
    IOBufferMemoryDescriptor *b=IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryPhysicallyContiguous),bytes,0xfffffc000ull);
    if (!b) return false;
    if (b->prepare()==kIOReturnSuccess) {
        IOByteCount run=0;
        *pa=b->getPhysicalSegment(0,&run,kIOMemoryMapperNone);
        *va=b->getBytesNoCopy();
        if (*pa && !(*pa&0x3fff) && run>=bytes && *va) {
            bzero(*va,bytes);
            return true;
        }
        b->complete();
    }
    b->release();
    return false;
}
