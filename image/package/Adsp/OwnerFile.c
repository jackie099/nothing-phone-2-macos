// SPDX-License-Identifier: BSD-2-Clause-Patent
// Files that this phone's owner gave to a driver, in a folder of root's: the folder is root's alone (0700), the file too (0600), without
// ACLs, links or a mount in between. Sound's firmware (Control.c) and the video decoder's (Gpu/Iris/PongIrisControl.c).
#include <sys/param.h>
#include <sys/errno.h>
#include <sys/kauth.h>
#include <sys/stat.h>
#include <sys/vnode.h>
#include <kern/kalloc.h>

static int check_owner(vnode_t node,vfs_context_t ctx,bool directory,off_t *size)
{
    struct vnode_attr attr={0};
    VATTR_INIT(&attr);
    VATTR_WANTED(&attr,va_uid);
    VATTR_WANTED(&attr,va_mode);
    VATTR_WANTED(&attr,va_nlink);
    VATTR_WANTED(&attr,va_data_size);
    VATTR_WANTED(&attr,va_acl);
    const int error=vnode_getattr(node,&attr,ctx);
    if (VATTR_IS_SUPPORTED(&attr,va_acl) && attr.va_acl) {
        const int entries=attr.va_acl->acl_entrycount;
        kauth_acl_free(attr.va_acl);
        if (entries) return EACCES;
    }
    if (error || !VATTR_IS_SUPPORTED(&attr,va_uid) || !VATTR_IS_SUPPORTED(&attr,va_mode) || attr.va_uid ||
        (attr.va_mode&07777)!=(directory?0700:0600)) return EACCES;
    if (directory) return vnode_isdir(node) ? 0 : EACCES;
    if (!vnode_isreg(node) || !VATTR_IS_SUPPORTED(&attr,va_nlink) || attr.va_nlink!=1 || !VATTR_IS_SUPPORTED(&attr,va_data_size)) return EACCES;
    *size=attr.va_data_size;
    return 0;
}
// 0: the file is there with exactly this size, and `bytes` has it. With NULL it is only looked at. ENOENT also before the disk is mounted.
int pong_owner_file(const char *directory,const char *name,void *bytes,uint32_t size);
int pong_owner_file(const char *directory,const char *name,void *bytes,uint32_t size)
{
    vfs_context_t ctx=vfs_context_kernel();
    vnode_t root=vfs_rootvnode(),dir=NULL,file=NULL;
    if (!root) return ENOENT;
    vnode_put(root);
    int error=vnode_lookup(directory,VNODE_LOOKUP_NOFOLLOW_ANY,&dir,ctx);
    if (error) return error;
    off_t there=0;
    error=check_owner(dir,ctx,true,&there);
    if (!error) error=vnode_lookupat(name,VNODE_LOOKUP_NOFOLLOW_ANY|VNODE_LOOKUP_NOCROSSMOUNT,&file,ctx,dir);
    vnode_put(dir);
    if (error) return error;
    error=check_owner(file,ctx,false,&there);
    if (!error && there!=size) error=EINVAL;
    if (!error && bytes && size) {
        int left=0;
        error=vn_rdwr(UIO_READ,file,(caddr_t)bytes,(int)size,0,UIO_SYSSPACE,0,vfs_context_ucred(ctx),&left,vfs_context_proc(ctx));
        if (!error && left) error=EINVAL;
    }
    vnode_put(file);
    return error;
}
