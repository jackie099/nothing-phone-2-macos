// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <sys/param.h>
#include <sys/systm.h>
#include <libkern/crypto/sha2.h>
#include "BtPipe.h"

// Use the boot's existing owner identity as an opaque input, domain
// separated from other radios. Keep only the locally administered result.
void bt_identity(const void *seed,unsigned n,uint8_t *out)
{
    static const char label[]="unixnu-pong-bluetooth";
    SHA256_CTX ctx;
    uint8_t digest[32];
    SHA256_Init(&ctx);
    SHA256_Update(&ctx,label,sizeof(label));
    SHA256_Update(&ctx,seed,n);
    SHA256_Final(digest,&ctx);
    memcpy(out,digest,6);
    out[0]=(out[0]&0xfe)|2;
    bzero(digest,sizeof(digest)); bzero(&ctx,sizeof(ctx));
}
