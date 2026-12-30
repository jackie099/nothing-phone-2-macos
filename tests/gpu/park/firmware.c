// Stands for the GMU's firmware: a block for each of its memories, and the two version words that the driver looks at.
#include <stddef.h>
#include <stdint.h>
const uint32_t PongAdrenoGmuFirmware[]={
    0,16,0,0, 0x11111111,0x22222222,0x33333333,0x44444444,
    0x4000,8,0,0, 0x55555555,0x66666666,
    0x10007fe0,20,0,0, 0x40000007,0,0,0,0x20010000};
const size_t PongAdrenoGmuFirmwareBytes=sizeof PongAdrenoGmuFirmware;
