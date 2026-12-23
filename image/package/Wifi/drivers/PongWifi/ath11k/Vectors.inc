/* Allocate only what the endpoint advertises. ath11k can retry with one.
 * Disable MSI while changing its address and explicitly clear PVM bits. */
int pci_alloc_irq_vectors(struct pci_dev *d, unsigned min, unsigned max, unsigned flags) {
  (void)flags;
  int cap=nw_board->msi_cap;
  u32 ctl,lo,hi,data,r;
  if(nw_board->cfg_read(cap+2,2,&ctl))return -EIO;
  unsigned n=1,mme=0,limit=1u<<((ctl>>1)&7);
  while(n<32 && n<limit && 2*n<=max){n*=2;mme++;}
  if(n<min||n>max||nw_board->msi_target(&lo,&hi,&data))return -ENOSPC;
  int wide=!!(ctl&0x80), off=cap+(wide?12:8);
  if((!wide&&hi)||(data&(n-1)))return -EINVAL;
  u32 enabled=(ctl&~0x70u)|(mme<<4)|1;
  if(nw_board->cfg_write(cap+2,2,ctl&~1u) ||
     nw_board->cfg_write(cap+4,4,lo) ||
     (wide&&nw_board->cfg_write(cap+8,4,hi)) ||
     nw_board->cfg_write(off,2,data) ||
     ((ctl&0x100)&&nw_board->cfg_write(off+4,4,0)) ||
     nw_board->cfg_write(cap+2,2,enabled) ||
     nw_board->cfg_read(cap+2,2,&r)||r!=enabled ||
     nw_board->cfg_read(cap+4,4,&r)||r!=lo ||
     (wide&&(nw_board->cfg_read(cap+8,4,&r)||r!=hi)) ||
     nw_board->cfg_read(off,2,&r)||r!=data ||
     ((ctl&0x100)&&(nw_board->cfg_read(off+4,4,&r)||r)))return -EIO;
  for(unsigned i=0;i<n;i++){
    g_msi[i].msg.address_lo=lo;g_msi[i].msg.address_hi=hi;
    g_msi[i].msg.data=data+i;g_msi[i].pci.msi_attrib.is_64=wide;
  }
  d->nvec=n;d->msi_enabled=1;d->irq=nw_board->irq_base;
  lx_log(6,"pci: MSI ctl %x -> %x vectors %u",ctl,enabled,n);
  return n;
}
