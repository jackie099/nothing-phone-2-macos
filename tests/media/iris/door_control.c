// SPDX-License-Identifier: BSD-2-Clause-Patent
// PongIrisControl.c as it is, and a way for door.cpp to let the model's time go on when nobody else is at the decoder.
#include "PongIrisControl.c"
void door_time(unsigned ms);
void door_time(unsigned ms)
{
    if (!lck_mtx_try_lock(&iris_lock)) return;
    iris_hw_ms(ms);
    lck_mtx_unlock(&iris_lock);
}
