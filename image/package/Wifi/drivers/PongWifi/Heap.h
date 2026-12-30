// SPDX-License-Identifier: BSD-2-Clause-Patent
// The Linux driver's heap. Every block is in one ring, so that a restart can give back what is left (Restart.h). Only the dispatcher's thread uses it.
struct HeapBlock {HeapBlock *next,*before;size_t bytes,spare;};
static_assert(sizeof(HeapBlock)==32);
HeapBlock heap={&heap,&heap,0,0};
size_t heapBytes;
void *alloc(size_t n) {
 if(n>SIZE_MAX-sizeof(HeapBlock))return nullptr;
 auto b=static_cast<HeapBlock *>(IOMallocData(n+sizeof(HeapBlock)));
 if(!b)return nullptr;
 b->bytes=n+sizeof(HeapBlock);
 b->next=heap.next;b->before=&heap;heap.next->before=b;heap.next=b;
 heapBytes+=b->bytes;
 return b+1;
}
void freeHeap(void *p) {
 if(!p)return;
 auto b=static_cast<HeapBlock *>(p)-1;
 b->before->next=b->next;b->next->before=b->before;
 const size_t bytes=b->bytes;
 heapBytes-=bytes;
 IOFreeData(b,bytes);
}
size_t freeWholeHeap(){
 const size_t bytes=heapBytes;
 while(heap.next!=&heap)freeHeap(heap.next+1);
 return bytes;
}
