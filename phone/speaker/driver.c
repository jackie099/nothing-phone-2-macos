// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, UniXNU contributors. All rights reserved.
// Object/CFPlugIn boilerplate adapted from UniXNU-liuqin-ipados27
// hal/ShengAudioPlugIn.c. See LICENSE.
#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach_time.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>
#include <os/log.h>
#include "PongPCM.h"

enum { kPlugIn=kAudioObjectPlugInObject, kDevice=2, kOutStream=3, kVolume=4, kMute=5 };
#define kDeviceUID "org.unixnu.pong.speaker.bottom"
#define kModelUID "org.unixnu.pong.speaker.model"
static const Float64 kRate=48000;
static const UInt32 kZeroPeriod=16384;
static AudioServerPlugInHostRef gHost;
static pthread_mutex_t gLock=PTHREAD_MUTEX_INITIALIZER;
static atomic_uint gRefs=1,gIoUsers,gActive=1,gMuted;
static _Atomic(float) gVolume=0.5f,gTarget=0.12589254f;
static atomic_ullong gOrigin,gSeed;
static double gTicks;
static _Atomic(PongPCM *) gPCM;
static atomic_bool gTimed; // this kernel keeps to the mark and plays left and right
static float gGain;
static io_connect_t gConnection;

static OSStatus connectService(void){
    if(gPCM)return PCM_GET(gPCM->online)?0:kAudioHardwareNotRunningError;
    io_service_t s=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching(PONG_SERVICE));
    if(!s)return kAudioHardwareNotRunningError;
    kern_return_t kr=IOServiceOpen(s,mach_task_self(),0,&gConnection);
    IOObjectRelease(s);
    if(kr){
        os_log_error(OS_LOG_DEFAULT,"pong Speaker open failed 0x%x",kr);
        return kAudioHardwareNotRunningError;
    }
    mach_vm_address_t a=0;mach_vm_size_t n=0;
    kr=IOConnectMapMemory64(gConnection,0,mach_task_self(),&a,&n,kIOMapAnywhere);
    PongPCM *r=(PongPCM *)(uintptr_t)a;
    const bool timed=!kr && n>=sizeof(*r); // a kernel from before 2026-12-31 ends its ring after mono[]
    if(kr||!a||n<offsetof(PongPCM,engaged)||r->magic!=PongMagic||r->capacity!=PongFrames){
        os_log_error(OS_LOG_DEFAULT,"pong Speaker mapping failed 0x%x",kr);
        if(!kr)IOConnectUnmapMemory64(gConnection,0,mach_task_self(),a);
        IOServiceClose(gConnection);gConnection=0;
        return kAudioHardwareNotRunningError;
    }
    // One mapping for the life of this driver host. Never unmap under IO.
    if(timed)PCM_SET(r->timed,1);
    gTimed=timed;
    gPCM=r;
    return 0;
}
static OSStatus call(unsigned selector){
    return IOConnectCallScalarMethod(gConnection,selector,NULL,0,NULL,NULL)?
        kAudioHardwareNotRunningError:0;
}
static const float kMinDb=-36;
static float clamp(float v){return !isfinite(v)||v<=0?0:v>1?1:v;}
static float toDb(float v){return kMinDb*(1-clamp(v));}
static float toScalar(float d){return clamp(1-d/kMinDb);}
static void updateLevel(void){
    float s=gVolume;
    gTarget=s>0?powf(10,toDb(s)/20):0;
    if(gPCM){
        PCM_SET(gPCM->levelMilli,(unsigned)(1000*s+0.5f));
        PCM_SET(gPCM->muted,atomic_load(&gMuted));
    }
}
static OSStatus Initialize(AudioServerPlugInDriverRef d,AudioServerPlugInHostRef host){
    gHost=host;
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    gTicks=1e9/kRate*tb.denom/tb.numer;
    gOrigin=mach_absolute_time();
    pthread_mutex_lock(&gLock);
    OSStatus rc=connectService();
    pthread_mutex_unlock(&gLock);
    os_log_error(OS_LOG_DEFAULT,"pong Speaker HAL initialized rc=%d timebase=%u/%u",rc,tb.numer,tb.denom);
    return 0; // StartIO retries a late open.
}
static void notify(AudioObjectID o,AudioObjectPropertySelector s,AudioObjectPropertySelector second){
    AudioObjectPropertyAddress changed[]={{s,kAudioObjectPropertyScopeGlobal,0},{second,kAudioObjectPropertyScopeGlobal,0}};
    if(gHost)gHost->PropertiesChanged(gHost,o,second?2:1,changed);
}
static OSStatus SetPropertyData(AudioServerPlugInDriverRef d,AudioObjectID o,pid_t pid,
    const AudioObjectPropertyAddress *a,UInt32 qs,const void *q,UInt32 size,const void *data){
    if(!a||!data)return kAudioHardwareIllegalOperationError;
    UInt32 s=a->mSelector;
    if(o==kVolume && (s==kAudioLevelControlPropertyScalarValue||s==kAudioLevelControlPropertyDecibelValue)){
        if(size!=sizeof(Float32))return kAudioHardwareBadPropertySizeError;
        float v=*(const Float32 *)data;
        if(!isfinite(v))return kAudioHardwareIllegalOperationError;
        pthread_mutex_lock(&gLock);
        gVolume=s==kAudioLevelControlPropertyScalarValue?clamp(v):toScalar(v);
        updateLevel();
        pthread_mutex_unlock(&gLock);
        notify(o,kAudioLevelControlPropertyScalarValue,kAudioLevelControlPropertyDecibelValue);
        return 0;
    }
    if((o==kMute&&s==kAudioBooleanControlPropertyValue)||(o==kOutStream&&s==kAudioStreamPropertyIsActive)){
        if(size!=sizeof(UInt32))return kAudioHardwareBadPropertySizeError;
        pthread_mutex_lock(&gLock);
        UInt32 value=!!*(const UInt32 *)data;
        if(o==kMute)gMuted=value;else gActive=value;
        updateLevel();
        pthread_mutex_unlock(&gLock);
        notify(o,s,0);return 0;
    }
    if(o==kOutStream && (s==kAudioStreamPropertyVirtualFormat||s==kAudioStreamPropertyPhysicalFormat)){
        if(size!=sizeof(AudioStreamBasicDescription))return kAudioHardwareBadPropertySizeError;
        const AudioStreamBasicDescription *f=data;
        return f->mSampleRate==kRate && f->mChannelsPerFrame==2 &&
            f->mBitsPerChannel==32 && f->mFormatID==kAudioFormatLinearPCM &&
            f->mBytesPerFrame==8 && f->mFramesPerPacket==1 && f->mBytesPerPacket==8 &&
            f->mFormatFlags==(kAudioFormatFlagIsFloat|kAudioFormatFlagsNativeEndian|kAudioFormatFlagIsPacked)?
            0:kAudioDeviceUnsupportedFormatError;
    }
    if(o==kDevice && s==kAudioDevicePropertyNominalSampleRate)
        return size==sizeof(Float64)&&*(const Float64 *)data==kRate?0:kAudioDeviceUnsupportedFormatError;
    return kAudioHardwareUnknownPropertyError;
}
static AudioStreamBasicDescription format(UInt32 channels) {
    AudioStreamBasicDescription f = {0};
    f.mSampleRate = kRate;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian | kAudioFormatFlagIsPacked;
    f.mBytesPerPacket = 4 * channels; f.mFramesPerPacket = 1; f.mBytesPerFrame = 4 * channels;
    f.mChannelsPerFrame = channels; f.mBitsPerChannel = 32;
    return f;
}
#define REPLY(type, value) do { if (inDataSize < sizeof(type)) return kAudioHardwareBadPropertySizeError; *(type *)outData = (value); *outDataSize = sizeof(type); return 0; } while (0)
#define REPLY_STR(text) REPLY(CFStringRef, CFSTR(text))
static HRESULT QueryInterface(void *self, REFIID uuid, LPVOID *out);
static ULONG AddRef(void *self) {(void)self; return atomic_fetch_add(&gRefs, 1) + 1;}
static ULONG Release(void *self) {(void)self; UInt32 r = atomic_load(&gRefs); while (r>1 && !atomic_compare_exchange_weak(&gRefs,&r,r-1)) {} return r>1?r-1:1;}
static OSStatus CreateDevice(AudioServerPlugInDriverRef d, CFDictionaryRef desc, const AudioServerPlugInClientInfo *c, AudioObjectID *o) {(void)d; (void)desc; (void)c; (void)o; return kAudioHardwareUnsupportedOperationError;}
static OSStatus DestroyDevice(AudioServerPlugInDriverRef d, AudioObjectID o) {(void)d; (void)o; return kAudioHardwareUnsupportedOperationError;}
static OSStatus AddDeviceClient(AudioServerPlugInDriverRef d, AudioObjectID o, const AudioServerPlugInClientInfo *c) {(void)d; (void)o; (void)c; return 0;}
static OSStatus RemoveDeviceClient(AudioServerPlugInDriverRef d, AudioObjectID o, const AudioServerPlugInClientInfo *c) {(void)d; (void)o; (void)c; return 0;}
static OSStatus PerformDeviceConfigurationChange(AudioServerPlugInDriverRef d, AudioObjectID o, UInt64 a, void *i) {(void)d; (void)o; (void)a; (void)i; return 0;}
static OSStatus AbortDeviceConfigurationChange(AudioServerPlugInDriverRef d, AudioObjectID o, UInt64 a, void *i) {(void)d; (void)o; (void)a; (void)i; return 0;}

// ---- Properties ------------------------------------------------------------------------------------------------------------------
static Boolean HasProperty(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a);
static OSStatus GetPropertyDataSize(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a,
                                    UInt32 qs, const void *q, UInt32 *size);
static OSStatus GetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a, UInt32 qs,
                                const void *q, UInt32 inDataSize, UInt32 *outDataSize, void *outData);

static OSStatus IsPropertySettable(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a, Boolean *out) {
    (void)d; (void)pid;
    *out = (o == kVolume && (a->mSelector == kAudioLevelControlPropertyScalarValue || a->mSelector == kAudioLevelControlPropertyDecibelValue)) ||
           (o == kMute && a->mSelector == kAudioBooleanControlPropertyValue) ||
           ((o == kOutStream) && (a->mSelector == kAudioStreamPropertyVirtualFormat || a->mSelector == kAudioStreamPropertyPhysicalFormat ||
                                                     a->mSelector == kAudioStreamPropertyIsActive)) ||
           (o == kDevice && a->mSelector == kAudioDevicePropertyNominalSampleRate);
    return HasProperty(d, o, pid, a) ? 0 : kAudioHardwareUnknownPropertyError;
}
static Boolean HasProperty(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a) {
    UInt32 size = 0;
    return GetPropertyDataSize(d, o, pid, a, 0, NULL, &size) == 0;
}

static OSStatus GetPropertyDataSize(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a,
                                    UInt32 qs, const void *q, UInt32 *size) {
    _Alignas(16) UInt8 scratch[1024]={0};
    UInt32 written = 0;
    OSStatus r = GetPropertyData(d, o, pid, a, qs, q, sizeof scratch, &written, scratch);
    if (r == 0) *size = written;
    return r;
}

static UInt32 objects(AudioObjectID o, AudioObjectPropertyScope scope, AudioObjectID *list) {
    UInt32 n = 0;
    if (o == kPlugIn) list[n++] = kDevice;
    else if (o == kDevice) {
        if (scope != kAudioObjectPropertyScopeInput) list[n++] = kOutStream;
        if (scope != kAudioObjectPropertyScopeInput) list[n++] = kMute;
        if (scope != kAudioObjectPropertyScopeInput) list[n++] = kVolume;
    }
    return n;
}

static OSStatus propertyData(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 qs, const void *q, UInt32 inDataSize,
                             UInt32 *outDataSize, void *outData) {
    const AudioObjectPropertySelector s = a->mSelector;
    if (o==kDevice && a->mScope==kAudioObjectPropertyScopeInput &&
        (s==kAudioDevicePropertyPreferredChannelsForStereo || s==kAudioDevicePropertyPreferredChannelLayout))
        return kAudioHardwareUnknownPropertyError;
    // Lists every object answers, empty here: custom properties ('cust'), and on the plug-in its boxes and clock devices. The audio
    // server's device manager reads them for each new device and drops a device whose answer is an unknown-property error (i525).
    if (o >= kPlugIn && o <= kMute && (s == kAudioObjectPropertyCustomPropertyInfoList || ((s == kAudioPlugInPropertyBoxList ||
        s == kAudioPlugInPropertyClockDeviceList) && o == kPlugIn) || ((s == 'taps') && o == kOutStream))) {
        *outDataSize = 0;
        return 0;
    }
    switch (o) {
    case kPlugIn:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioPlugInClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kAudioObjectUnknown);
        case kAudioObjectPropertyManufacturer: REPLY_STR("UniXNU");
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList: {
            if (inDataSize < sizeof(AudioObjectID)) {*outDataSize = 0; return 0;}
            ((AudioObjectID *)outData)[0] = kDevice; *outDataSize = sizeof(AudioObjectID); return 0;
        }
        case kAudioPlugInPropertyTranslateUIDToDevice: {
            CFStringRef uid = q && qs >= sizeof(CFStringRef) ? *(const CFStringRef *)q : NULL;
            REPLY(AudioObjectID, uid && CFStringCompare(uid, CFSTR(kDeviceUID), 0) == kCFCompareEqualTo ? kDevice : kAudioObjectUnknown);
        }
        case kAudioPlugInPropertyResourceBundle: REPLY_STR("");
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kDevice:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioDeviceClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kPlugIn);
        case kAudioObjectPropertyName: REPLY_STR("pong Speaker");
        case kAudioObjectPropertyManufacturer: REPLY_STR("UniXNU");
        case kAudioDevicePropertyDeviceUID: REPLY_STR(kDeviceUID);
        case kAudioDevicePropertyModelUID: REPLY_STR(kModelUID);
        case kAudioObjectPropertyModelName: REPLY_STR("pong Speaker");
        case kAudioObjectPropertySerialNumber: REPLY_STR("0001");
        case kAudioObjectPropertyFirmwareVersion: REPLY_STR("1.0");
        case kAudioObjectPropertyIdentify: REPLY(UInt32, 0);
        // Private device properties the audio server reads for each new device (i526: 'accs' and 'auto' were its last unanswered ones).
        case 'accs': REPLY(UInt32, 0);
        case 'auto': REPLY(UInt32, 0);
        case kAudioObjectPropertyElementName: REPLY_STR("");
        case kAudioDevicePropertyConfigurationApplication: REPLY_STR("com.apple.Preferences");
        case kAudioDevicePropertyTransportType: REPLY(UInt32, kAudioDeviceTransportTypeBuiltIn);
        case kAudioDevicePropertyRelatedDevices: REPLY(AudioObjectID, kDevice);
        case kAudioDevicePropertyClockDomain: REPLY(UInt32, 0);
        case kAudioDevicePropertyDeviceIsAlive: {
            PongPCM *r=gPCM;
            REPLY(UInt32, !r || PCM_GET(r->online));
        }
        case kAudioDevicePropertyDeviceIsRunning: REPLY(UInt32, gIoUsers > 0);
        case kAudioDevicePropertyDeviceCanBeDefaultDevice: REPLY(UInt32, a->mScope != kAudioObjectPropertyScopeInput);
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice: REPLY(UInt32, a->mScope != kAudioObjectPropertyScopeInput);
        // The kernel keeps PongLatency; the DSP and the amplifier take about 5 ms more. Without the mark: an estimate including
        // four DSP slots and a warm FIFO.
        case kAudioDevicePropertyLatency: REPLY(UInt32, gTimed ? PongLatency+240 : 11520);
        case kAudioDevicePropertySafetyOffset: REPLY(UInt32, 1024);
        case kAudioDevicePropertyNominalSampleRate: REPLY(Float64, kRate);
        case kAudioDevicePropertyAvailableNominalSampleRates: REPLY(AudioValueRange, ((AudioValueRange){kRate, kRate}));
        case kAudioDevicePropertyIsHidden: REPLY(UInt32, 0);
        case kAudioDevicePropertyZeroTimeStampPeriod: REPLY(UInt32, kZeroPeriod);
        case kAudioDevicePropertyClockIsStable: REPLY(UInt32, 1);
        // Raw: the zero time stamps are exact (one host clock), so smoothing only delays the audio server's view of them.
        case kAudioDevicePropertyClockAlgorithm: REPLY(UInt32, kAudioDeviceClockAlgorithmRaw);
        case kAudioDevicePropertyPreferredChannelsForStereo: {
            if (inDataSize < 2 * sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            ((UInt32 *)outData)[0] = 1; ((UInt32 *)outData)[1] = a->mScope == kAudioObjectPropertyScopeInput ? 1 : 2;
            *outDataSize = 2 * sizeof(UInt32); return 0;
        }
        case kAudioDevicePropertyPreferredChannelLayout: {
            const UInt32 channels = a->mScope == kAudioObjectPropertyScopeInput ? 1 : 2;
            const UInt32 bytes = (UInt32)(offsetof(AudioChannelLayout, mChannelDescriptions) + channels * sizeof(AudioChannelDescription));
            if (inDataSize < bytes) return kAudioHardwareBadPropertySizeError;
            AudioChannelLayout *l = outData;
            memset(l, 0, bytes);
            l->mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions;
            l->mNumberChannelDescriptions = channels;
            l->mChannelDescriptions[0].mChannelLabel = channels == 1 ? kAudioChannelLabel_Mono : kAudioChannelLabel_Left;
            if (channels == 2) l->mChannelDescriptions[1].mChannelLabel = kAudioChannelLabel_Right;
            *outDataSize = bytes; return 0;
        }
        case kAudioObjectPropertyOwnedObjects:
        case kAudioDevicePropertyStreams:
        case kAudioObjectPropertyControlList: {
            AudioObjectID list[3];
            UInt32 n = objects(kDevice, a->mScope, list), out = 0;
            for (UInt32 i = 0; i < n; ++i) {
                if (s == kAudioDevicePropertyStreams && list[i] != kOutStream) continue;
                if (s == kAudioObjectPropertyControlList && list[i] == kOutStream) continue;
                if ((out + 1) * sizeof(AudioObjectID) > inDataSize) break;
                ((AudioObjectID *)outData)[out++] = list[i];
            }
            *outDataSize = out * (UInt32)sizeof(AudioObjectID); return 0;
        }
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kOutStream: {
        const UInt32 channels = 2;
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioStreamClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kDevice);
        case kAudioObjectPropertyName: REPLY_STR("pong Speaker");
        case kAudioObjectPropertyOwnedObjects: *outDataSize = 0; return 0;
        case kAudioStreamPropertyIsActive: REPLY(UInt32, gActive);
        case kAudioStreamPropertyDirection: REPLY(UInt32, 0);
        case kAudioStreamPropertyTerminalType: REPLY(UInt32, kAudioStreamTerminalTypeSpeaker);
        case kAudioStreamPropertyStartingChannel: REPLY(UInt32, 1);
        case kAudioStreamPropertyLatency: REPLY(UInt32, 0);
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat: REPLY(AudioStreamBasicDescription, format(channels));
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats: {
            AudioStreamRangedDescription r = {format(channels), {kRate, kRate}};
            REPLY(AudioStreamRangedDescription, r);
        }
        default: return kAudioHardwareUnknownPropertyError;
        }
    }
    case kMute:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioBooleanControlClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioMuteControlClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kDevice);
        case kAudioObjectPropertyOwnedObjects: *outDataSize = 0; return 0;
        case kAudioControlPropertyScope: REPLY(AudioObjectPropertyScope, kAudioObjectPropertyScopeOutput);
        case kAudioControlPropertyElement: REPLY(AudioObjectPropertyElement, kAudioObjectPropertyElementMain);
        case kAudioBooleanControlPropertyValue: REPLY(UInt32, gMuted);
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kVolume:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioLevelControlClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioVolumeControlClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kDevice);
        case kAudioObjectPropertyOwnedObjects: *outDataSize = 0; return 0;
        case kAudioControlPropertyScope: REPLY(AudioObjectPropertyScope, kAudioObjectPropertyScopeOutput);
        case kAudioControlPropertyElement: REPLY(AudioObjectPropertyElement, kAudioObjectPropertyElementMain);
        case kAudioLevelControlPropertyScalarValue: REPLY(Float32, gVolume);
        case kAudioLevelControlPropertyDecibelValue: REPLY(Float32, toDb(gVolume));
        case kAudioLevelControlPropertyDecibelRange: REPLY(AudioValueRange, ((AudioValueRange){kMinDb, 0.0}));
        case kAudioLevelControlPropertyConvertScalarToDecibels:
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            *(Float32 *)outData = toDb(*(Float32 *)outData); *outDataSize = sizeof(Float32); return 0;
        case kAudioLevelControlPropertyConvertDecibelsToScalar:
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            *(Float32 *)outData = toScalar(*(Float32 *)outData); *outDataSize = sizeof(Float32); return 0;
        default: return kAudioHardwareUnknownPropertyError;
        }
    default:
        return kAudioHardwareBadObjectError;
    }
}

static OSStatus GetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a, UInt32 qs,
                                const void *q, UInt32 inDataSize, UInt32 *outDataSize, void *outData) {
    if(!a||!outDataSize||(!outData&&inDataSize))return kAudioHardwareIllegalOperationError;
    return propertyData(o,a,qs,q,inDataSize,outDataSize,outData);
}

static OSStatus StartIO(AudioServerPlugInDriverRef d,AudioObjectID o,UInt32 id){
    if(o!=kDevice)return kAudioHardwareBadObjectError;
    OSStatus r=0;
    pthread_mutex_lock(&gLock);
    if(!gIoUsers){
        const bool before=gTimed;
        r=connectService();
        PongPCM *ring=gPCM;
        if(!r&&gTimed)PCM_SET(ring->markSeq,0); // the clock begins anew
        if(!r)r=call(PongStart);
        if(!r&&gTimed!=before)notify(kDevice,kAudioDevicePropertyLatency,0);
        if(!r&&gTimed){
            // The amplifiers need about 0.1 s. Begin the clock when they are on: a sound is heard from its beginning and in
            // step with the picture, instead of late by all of their start.
            for(int i=0;i<250&&!PCM_GET(ring->engaged)&&!PCM_GET(ring->sleeping);++i)usleep(2000);
        }
        if(!r){
            gOrigin=mach_absolute_time();
            ++gSeed;
            gGain=0;
            updateLevel();
        }
    }
    if(!r)++gIoUsers;
    pthread_mutex_unlock(&gLock);
    return r;
}
static OSStatus StopIO(AudioServerPlugInDriverRef d,AudioObjectID o,UInt32 id){
    if(o!=kDevice)return kAudioHardwareBadObjectError;
    OSStatus r=0;
    pthread_mutex_lock(&gLock);
    if(gIoUsers && !--gIoUsers)r=call(PongStop);
    pthread_mutex_unlock(&gLock);
    return r;
}
static OSStatus GetZeroTimeStamp(AudioServerPlugInDriverRef d,AudioObjectID o,UInt32 id,
                                Float64 *sample,UInt64 *host,UInt64 *seed){
    if(o!=kDevice)return kAudioHardwareBadObjectError;
    uint64_t t=gOrigin,now=mach_absolute_time();
    uint64_t periods=(uint64_t)((now-t)/(gTicks*kZeroPeriod));
    *sample=periods*(double)kZeroPeriod;
    *host=t+(uint64_t)(*sample*gTicks+0.5);
    *seed=gSeed;
    return 0;
}
static OSStatus WillDoIOOperation(AudioServerPlugInDriverRef d,AudioObjectID o,UInt32 client,
                                   UInt32 op,Boolean *will,Boolean *inPlace){
    *will=op==kAudioServerPlugInIOOperationWriteMix;
    *inPlace=true;
    return 0;
}
static OSStatus BeginIOOperation(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client,
    UInt32 op, UInt32 frames, const AudioServerPlugInIOCycleInfo *info){return 0;}

static float inRange(float v){return !isfinite(v)?0:v>1?1:v< -1?-1:v;}
// One HAL writer per output stream. No locks, IOKit, file access, allocation
// or logging on this path. Never overwrite unconsumed audio on a late DSP.
static OSStatus DoIOOperation(AudioServerPlugInDriverRef d,AudioObjectID o,AudioObjectID stream,
    UInt32 client,UInt32 op,UInt32 frames,const AudioServerPlugInIOCycleInfo *info,void *main,void *secondary){
    if(o!=kDevice||stream!=kOutStream)return kAudioHardwareBadObjectError;
    if(op!=kAudioServerPlugInIOOperationWriteMix)return kAudioHardwareUnsupportedOperationError;
    if((!main&&frames)||frames>PongFrames)return kAudioHardwareIllegalOperationError;
    if(!gIoUsers)return kAudioHardwareNotRunningError;
    PongPCM *r=gPCM;
    if(!r||!PCM_GET(r->online))return kAudioHardwareNotRunningError;
    if(PCM_GET(r->sleeping)){gGain=0;return 0;}
    unsigned put=PCM_GET(r->put),used=put-PCM_GET(r->take);
    if(used>PongFrames-frames){
        __atomic_fetch_add(&r->overruns,1,__ATOMIC_RELAXED);
        gGain=0;
        return 0;
    }
    float gain=gGain,target=(gMuted||!gActive)?0:gTarget;
    const float *p=main;
    const bool timed=gTimed;
    for(unsigned i=0;i<frames;++i){
        const float left=inRange(p[i*2]),right=inRange(p[i*2+1]),step=1.0f/480;
        const unsigned at=(put+i)&(PongFrames-1);
        gain+=target-gain>step?step:gain-target>step?-step:target-gain;
        PCM_SET(r->mono[at],(int32_t)(0.5f*(left+right)*gain*2147483392.0f));
        if(timed)PCM_SET(r->side[at],(int32_t)(0.5f*(left-right)*gain*2147483392.0f));
    }
    gGain=gain;
    if(timed&&info&&(info->mOutputTime.mFlags&kAudioTimeStampSampleTimeValid))
        pongSetMark(r,put,gOrigin+(uint64_t)(info->mOutputTime.mSampleTime*gTicks+0.5));
    PCM_SET(r->put,put+frames);
    __atomic_fetch_add(&r->callbacks,1,__ATOMIC_RELAXED);
    return 0;
}
static OSStatus EndIOOperation(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client, UInt32 op, UInt32 frames, const AudioServerPlugInIOCycleInfo *info) {
    (void)d; (void)o; (void)client; (void)op; (void)frames; (void)info; return 0;
}

static AudioServerPlugInDriverInterface gInterface = {
    NULL, QueryInterface, AddRef, Release, Initialize, CreateDevice, DestroyDevice, AddDeviceClient, RemoveDeviceClient,
    PerformDeviceConfigurationChange, AbortDeviceConfigurationChange, HasProperty, IsPropertySettable, GetPropertyDataSize,
    GetPropertyData, SetPropertyData, StartIO, StopIO, GetZeroTimeStamp, WillDoIOOperation, BeginIOOperation, DoIOOperation, EndIOOperation};
static AudioServerPlugInDriverInterface *gInterfacePtr = &gInterface;

static HRESULT QueryInterface(void *self, REFIID uuid, LPVOID *out) {
    if(!out)return E_POINTER;
    *out=NULL;
    CFUUIDRef requested = CFUUIDCreateFromUUIDBytes(NULL, uuid);
    HRESULT r = E_NOINTERFACE;
    if (CFEqual(requested, IUnknownUUID) || CFEqual(requested, kAudioServerPlugInDriverInterfaceUUID)) {
        AddRef(self);
        *out = &gInterfacePtr;
        r = S_OK;
    }
    CFRelease(requested);
    return r;
}

__attribute__((visibility("default"))) void *PongSpeaker_Create(CFAllocatorRef allocator, CFUUIDRef type) {
    (void)allocator;
    if (!type || !CFEqual(type, kAudioServerPlugInTypeUUID)) return NULL;
    return &gInterfacePtr;
}
