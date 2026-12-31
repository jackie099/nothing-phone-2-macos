# Origins

What has no other word about it in the file itself or below is

> Copyright (c) 2026, the authors of this repository. BSD-2-Clause-Patent.

A file's own licence line comes first. No single licence fits all: the texts are in `LICENSES/` and, for parts taken as a whole, beside them.

| From | Licence | Where here |
|---|---|---|
| [UniXNU](https://github.com/UniXNU/UniXNU) 45d3308 and its parts ArmCpu, ArmDTPlatform, GopFramebuffer, NativeMetal, Adreno740, AppleKeyStoreState. Copyright (c) 2026, UniXNU contributors; (c) 2026 NativeAdreno contributors | BSD-2-Clause-Patent and MIT | the frame of `image/`, `image/patches/`, `image/package/{Gpu,GpuWs,KeyStore,Smp,Usb}`, `build/45d3308/*.patch`, `phone/unixnu/`, `tests/power/keystore/old/`, `tests/system/ref/` |
| [UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng). Copyright (c) 2026, UniXNU contributors | BSD-2-Clause-Patent | `image/package/{Touch,Light,Panel,Gpu}`, `image/package/Wifi/drivers/PongWifi/WifiScan*.h`, `image/scripts/` (`LICENSE.sheng`), `phone/camera/` |
| UniXNU's Ath12kWifi, QcaBluetooth, QcomDwc3, QcomIris, QcomCamera, NativeIOA2Audio, NativeTouchID, QcomQshSensors. No licence file in some of them; their files say it in the first line | BSD-2-Clause-Patent; the decoder also GPL-2.0-only | `image/package/Wifi/`, `image/package/Gpu/Iris/`, `image/package/Slpi/`, `phone/finger/daemon/` (unchanged NativeTouchID) |
| [Chengdong-Yu/UniXNU-pong](https://github.com/Chengdong-Yu/UniXNU-pong), the other port for this phone. Copyright (c) 2026, UniXNU contributors | BSD-2-Clause-Patent; `PongHostPhy.h` GPL-2.0-only | `image/package/Usb/Host/`, `image/package/Adsp/`, `image/package/Lights/PongAw20036*`, some kernel patches |
| [Chengdong-Yu/uefi-pong](https://github.com/Chengdong-Yu/uefi-pong), after Mu-Silicium and EDK II | BSD-2-Clause and as in its files | lines in `image/firmware/uefi-pong-unixnu-ram.patch` |
| [GuangYiDing/OPPO-Pad-Mini-macOS-Release](https://github.com/GuangYiDing/OPPO-Pad-Mini-macOS-Release). Copyright (c) 2026, UniXNU contributors. Copyright (c) 2026, OPPO Pad Mini (OPD2515) Native macOS Port contributors | BSD-2-Clause-Patent | `image/package/Panel/`, `image/package/Ufs/RootVolumeName.h`, `image/package/PongDispGate.h`, `image/package/Adsp/{PongSmc.cpp,Opd2515SmcProto.h,Opd2515BatteryPack.h,Battery.cpp}`, `image/package/Gpu/{PongThermalLevel.h,PongThermalMac.cpp}`, `image/package/Sleep/{PongDispCold.cpp,PongUfsPark.h,PongSleepVotes.h}`, `image/package/Wifi/drivers/PongWifi/{Opd2515WifiWatch.h,Opd2515Sae.h,Cmac.inc}`, `tests/power/wifi/{watch_rules.cpp,sae_maths.cpp,sae_test.c}`, `phone/camera/{OPDPicture.h,OPDRawHdIsp.h,auto.c}`, `tests/media/smc*`, `tests/power/cpu/thermal.cpp` |
| [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos). Copyright (c) 2026 yzddMr6 and contributors | BSD-2-Clause-Patent | what the charge limit's key means (`Opd2515SmcProto.h`), through the OPPO port |
| [lenzhang/UniXNU-xiaomipad8pro](https://github.com/lenzhang/UniXNU-xiaomipad8pro). Copyright (c) 2026, Leo Zhang | GPL-2.0-or-later as a whole | no code; its documentation showed how macOS asks for the energy modes and for a key store |
| [menglilongxia/UniXNU-liuqin-ipados27](https://github.com/menglilongxia/UniXNU-liuqin-ipados27), dddqmmx/UniXNU-diting, [Emilelu/UniXNU-mondrian](https://github.com/Emilelu/UniXNU-mondrian), Emilelu/UniXNU-sm8475-common, UniXNU-iceland. Copyright (c) 2026, UniXNU contributors | BSD-2-Clause-Patent | single functions, named where they are |
| blu-sharky | BSD-2-Clause | `image/package/Ufs/` (`LICENSES.txt`) |
| Linux: drivers for the GPU's management unit, video decoder, eUSB2 PHY, system cache table, camera PHY. Copyright (c) 2011-2015, The Linux Foundation; (C) 2016-2018 Linaro Ltd.; and as in the files | GPL-2.0-only | `image/package/Gpu/Iris/`, `image/package/Gpu/PongAdreno{CpProfile.h,Clocks.c,Gmu.c,Hfi.c,Registers.h}`, `image/package/Gpu/PongLlccTable.h`, the tables of the CSIPHY in `image/package/Gpu/PongCameraPipe.h`, `image/package/Usb/Host/{PongHostPhy.h,PongHostRole.h}`, `tests/power/llcc/sm8450.inc` |
| Nothing's kernel for this phone (SM8475). Copyright (c) 2002,2007-2021, The Linux Foundation; (c) 2022 Qualcomm Innovation Center, Inc. | GPL-2.0-only | numbers and orders of steps in the same GPU files and `PongAdrenoPowerProfile.h` |
| Linux: ath11k | BSD-3-Clause-Clear, not copied here | the build takes it from Linux and changes it with `image/package/Wifi/scripts/` |
| Mesa 85fda3b | MIT | all of `mesa/pong.patch` |
| Apple's XNU 12377.121.6 | APSL-2.0 | `image/xnu/`, the kernel parts of `image/patches/xnu-12377/` and `build/45d3308/start.patch`, `tests/system/ref/ubc_subr.c`. Changed for this phone in December 2026 |
| Apple's IONetworkingFamily 188 | APSL-2.0 | `image/scripts/IONetworkingFamily-188/`, unchanged headers |

Facts, not code, were read from the phone's own programs and from Linux: register numbers, message numbers, times. No program, firmware or key of Apple, Qualcomm, Nothing,
Goodix or others is in this repository. The digests (SHA-256) in the scripts name such files so that a wrong one is refused.

`image/board.toml` has short before-and-after byte patterns that change unmodified macOS programs in memory, where they need something that this chip has not.
