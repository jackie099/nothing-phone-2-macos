// SPDX-License-Identifier: BSD-2-Clause-Patent
// Aggregate counters only. Keep the original kern.pong_air wire text intact.
#pragma once
enum PongAirMetric {
 AirCaps, AirPowerOn, AirPowerOff, AirAvailable, AirAvailableError,
 AirDirected, AirScanDone, AirRejected, AirLastError, AirProfileUp,
 AirLeaveIdle, AirLeaveBusy, AirLeaveUp, AirCurrent, AirResult, AirMetricCount
};
extern unsigned pong_air_boot_counts[AirMetricCount];
