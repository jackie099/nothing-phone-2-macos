// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "PongPCM.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
namespace Endpoint {
extern unsigned awake,available,clients,opens,starts,stops,maps,epoch,playing,stopAt,origin;
bool publish();
void offline();
IOBufferMemoryDescriptor *acquire(unsigned &generation);
}
