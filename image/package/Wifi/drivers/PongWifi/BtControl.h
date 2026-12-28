// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included in WifiControl.c to share its no-ACL, single-link owner checks.
extern int pong_bt_request(unsigned);
extern unsigned pong_bt_state(void);
int pong_bt_load(int, uint8_t *, unsigned, unsigned *);

int
pong_bt_load(int nvm, uint8_t *dst, unsigned limit, unsigned *used)
{
    vfs_context_t ctx = vfs_context_kernel();
    vnode_t dir = NULL, f = NULL;
    off_t size = 0;
    const char *name = nvm ? "hpnv21g.bin" : "hpbtfw21.tlv";
    int rc = vnode_lookup("/private/var/root/.pong-bt", VNODE_LOOKUP_NOFOLLOW_ANY, &dir, ctx);
    if (rc) return rc;
    rc = check_owner(dir, ctx, 1, &size);
    if (!rc) rc = vnode_lookupat(name, VNODE_LOOKUP_NOFOLLOW_ANY | VNODE_LOOKUP_NOCROSSMOUNT,
                                  &f, ctx, dir);
    vnode_put(dir);
    if (rc) return rc;
    rc = check_owner(f, ctx, 0, &size);
    if (!rc && (size < 4 || size > limit)) rc = EFBIG;
    if (!rc) {
        int left = 0;
        rc = vn_rdwr(UIO_READ, f, (caddr_t)dst, (int)size, 0, UIO_SYSSPACE, 0,
                     vfs_context_ucred(ctx), &left, vfs_context_proc(ctx));
        if (!rc && left) rc = EIO;
        if (!rc) *used = (unsigned)size;
    }
    vnode_put(f);
    return rc;
}

static int sysctl_pong_bt SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value = (int)pong_bt_state();
    int rc = sysctl_handle_int(oidp, &value, 0, req);
    if (rc || !req->newptr) return rc;
    // XNU repeats a sysctl that answers EAGAIN, for ever and deaf to signals
    rc = pong_bt_request((unsigned)value);
    return rc==EAGAIN ? EBUSY : rc;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_bt, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_bt, "I", "WCN6855 1 firmware/version/passive LE, 2 ROM only, 3 attach with boot opt-in, 4 test: fail the running link once, 0 cancel");

int pong_bt_flag(void);
int pong_bt_overlay_check(void);
static int
bt_metadata(vnode_t dir, const char *name, int entries, off_t bytes)
{
    vfs_context_t ctx = vfs_context_kernel();
    vnode_t vp = NULL;
    int rc = vnode_lookupat(name, VNODE_LOOKUP_NOFOLLOW_ANY | VNODE_LOOKUP_NOCROSSMOUNT,
                            &vp, ctx, dir);
    if (rc) return rc;
    if (!entries && !bytes) {
        off_t size = -1;
        rc = check_owner(vp, ctx, 0, &size);
        if (!rc && size != 0) rc = EINVAL;
    } else {
        struct vnode_attr a;
        VATTR_INIT(&a);
        VATTR_WANTED(&a,va_uid); VATTR_WANTED(&a,va_mode); VATTR_WANTED(&a,va_acl);
        if (entries) { VATTR_WANTED(&a,va_nchildren); }
        else { VATTR_WANTED(&a,va_nlink); VATTR_WANTED(&a,va_data_size); }
        rc = vnode_getattr(vp, &a, ctx);
        if (VATTR_IS_SUPPORTED(&a,va_acl) && a.va_acl) {
            if (a.va_acl->acl_entrycount) rc = EACCES;
            kauth_acl_free(a.va_acl);
        }
        if (!rc && (!VATTR_IS_SUPPORTED(&a,va_uid) || a.va_uid ||
                    !VATTR_IS_SUPPORTED(&a,va_mode) || (a.va_mode&07777)!=0755)) rc = EACCES;
        if (!rc && entries && (!vnode_isdir(vp) ||
            (VATTR_IS_SUPPORTED(&a,va_nchildren) && a.va_nchildren!=(unsigned)entries))) rc = EINVAL;
        if (!rc && !entries && (!vnode_isreg(vp) || !VATTR_IS_SUPPORTED(&a,va_nlink) ||
            a.va_nlink!=1 || !VATTR_IS_SUPPORTED(&a,va_data_size) || a.va_data_size!=bytes)) rc = EINVAL;
    }
    vnode_put(vp);
    return rc;
}
static int
bt_check(int overlay)
{
    vnode_t dir = NULL;
    vfs_context_t ctx = vfs_context_kernel();
    int rc = vnode_lookup("/private/var/root/.pong-bt", VNODE_LOOKUP_NOFOLLOW_ANY, &dir, ctx);
    if (rc) return rc;
    off_t size = 0;
    rc = check_owner(dir, ctx, 1, &size);
    if (!rc) rc = bt_metadata(dir, "auto", 0, 0);
    if (overlay && !rc) {
        // Installed once by the owner. Code identity is pinned by the trust cache.
        rc = bt_metadata(dir, "bt2", 2, 0);
        if (!rc) rc = bt_metadata(dir, "bt2/lib", 1, 0);
        if (!rc) rc = bt_metadata(dir, "bt2/sbin", 2, 0);
        if (!rc) rc = bt_metadata(dir, "bt2/lib/QcaBTType0.dylib", 0, 34192);
        if (!rc) rc = bt_metadata(dir, "bt2/sbin/BlueTool", 0, 36048);
        if (!rc) rc = bt_metadata(dir, "bt2/sbin/bluetoothd", 0, 12457648);
        if (rc) printf("PongBT: runtime check rc=%d\n",rc);
    }
    vnode_put(dir);
    return rc;
}
int pong_bt_flag(void) { return !bt_check(0); }
int pong_bt_overlay_check(void) { return bt_check(1); }
