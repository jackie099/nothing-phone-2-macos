// SPDX-License-Identifier: BSD-2-Clause-Patent
// PongQuiet.c on the host's kernel model.
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "kernel.h"
struct request {int value;bool newptr;char *out;size_t size;};
#define SYSCTL_HANDLER_ARGS (void *oidp,void *arg1,int arg2,struct request *req)
#define SYSCTL_PROC(...)
static int sysctl_handle_int(void *o,int *value,int n,struct request *req) {(void)o;(void)n;if (req->newptr) *value=req->value;return 0;}
#define SYSCTL_OUT(req,text,length) (strlcpy((req)->out,text,(req)->size),(void)(length),0)
#define kauth_cred_get() 0
#define kauth_cred_issuser(x) 1
static bool PE_parse_boot_argn(const char *name,void *out,int size) {(void)name;(void)out;(void)size;return false;}
#include "PongQuiet.body.c"
void host_allow(int value) {struct request r={.value=value,.newptr=true};quiet_control(0,0,0,&r);}
void host_status(char *out,size_t size) {struct request r={.out=out,.size=size};quiet_status(0,0,0,&r);}
