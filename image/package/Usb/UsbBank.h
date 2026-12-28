// SPDX-License-Identifier: BSD-2-Clause-Patent
// USB's context bank as the touch driver has to find it (Touch/GpiMemory.h): a bypass, or once the port has been a host, the map of the whole
// memory. It changes at most once, in installIdentity() (Host/PongHostRole.h). Included inside namespace PongUsb.
struct UsbBank { uint32_t bar, control; };
static UsbBank usbBank = {0x10000, 0};
static unsigned usbBankMoving;
