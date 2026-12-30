/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The sensor lies under the display: the display lights the finger, and the touch screen tells when it is there. */
#ifndef PONG_FINGER_SCREEN_H
#define PONG_FINGER_SCREEN_H
enum {PongLightOff, PongLightRing, PongLightDisc};      /* the ring shows where to press, the disc lights the finger for a picture */
extern const char *pong_finger_screen_program;          /* screen/pong-finger-screen.m, where the desktop's user can start it */
int pong_finger_touch(int *x, int *y);                  /* 1 while a finger is on the glass, at these panel pixels; 0; -1 with errno */
int pong_finger_dark(void);                             /* 1 unless the panel is surely lit */
/* 0, or -1 with errno: EAGAIN the panel is dark, ENXIO nobody is logged in, ENOENT the program is missing. The disc lasts 3 s at most.
 * Only for one thread. */
int pong_finger_light(int mode);
void pong_finger_tick(void);                            /* a short push of the vibration motor: the picture was taken */
void pong_finger_light_guard(void);                     /* from now on the light goes out however this process ends */
#endif
