/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What pong_goodix_bridge.c offers besides sheng_fpc_bridge.h: other folders than the usual ones, for the command line tool. */
#ifndef PONG_GOODIX_BRIDGE_H
#define PONG_GOODIX_BRIDGE_H
#include <stdbool.h>
#define PONG_FINGER_HOME "/private/var/root/.pong-finger"       /* firmware/, fs/ and the list "fingers" */
struct pong_finger_folders {char home[512], firmware[512], files[512]; bool any_owner;};   /* any_owner: for tests, skips the check of owner and mode */
extern struct pong_finger_folders pong_finger_folders;          /* to be changed before sheng_fpc_open */
int pong_finger_folders_ok(void);                               /* 0, or -1 with errno */
int pong_finger_on_sensor(void);                                /* 1, 0, or -1 with errno */
enum {PongFingerSettleMs = 300, PongFingerGone = 1};            /* from the disc to the picture; ta_status: lifted before the picture */
#endif
