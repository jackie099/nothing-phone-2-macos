#include "../kernel.h"
#define STARTUP(system,rank,function) static void (*const at_start)(void) __attribute__((unused))=function
