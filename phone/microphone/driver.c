// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, UniXNU contributors. All rights reserved.
// "pong Microphone": one mono input at 48 kHz, from the ring that the kernel fills (PongMicPCM.h). The sibling of PongSpeaker.driver and
// written after it. Object/CFPlugIn boilerplate adapted from UniXNU-liuqin-ipados27 hal/ShengAudioPlugIn.c. See LICENSE.
// macOS asks the user before a program gets any of this. Nothing here stores, prints or sends sound.
#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach_time.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <os/log.h>
#include "PongMicPCM.h"

enum { kPlugIn=kAudioObjectPlugInObject, kDevice=2, kInStream=3, kVolume=4, kMute=5 };
#define kDeviceUID "org.unixnu.pong.microphone"
#define kModelUID "org.unixnu.pong.microphone.model"
#define GET(x) __atomic_load_n(&(x),__ATOMIC_ACQUIRE)
static const Float64 kRate=48000;
// The kernel writes 10 ms at a time and looks every 2 ms, so the newest sound is up to 12 ms old, more when the worker is busy.
// 43 ms leaves room for that, and the ring of 1.4 s for the largest buffer.
enum { kZeroPeriod=16384, kSafety=2048, kLatency=480 };
static AudioServerPlugInHostRef gHost;
static pthread_mutex_t gLock=PTHREAD_MUTEX_INITIALIZER;
static atomic_uint gRefs=1,gIoUsers,gActive=1,gMuted;
static _Atomic(float) gVolume=0.5f,gTarget=1;           // the middle is 0 dB, the sound as it comes
static atomic_ullong gOrigin,gSeed;                     // of the kernel's frame 0
static double gTicks;
static _Atomic(const PongMicPCM *) gPCM;
static float gGain;
static io_connect_t gConnection;

static OSStatus connectService(void){
    const PongMicPCM *old=gPCM;
    if(old)return GET(old->online)?0:kAudioHardwareNotRunningError;
    io_service_t s=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching(PONG_MIC_SERVICE));
    if(!s)return kAudioHardwareNotRunningError;
    kern_return_t kr=IOServiceOpen(s,mach_task_self(),0,&gConnection);
    IOObjectRelease(s);
    if(kr){
        os_log_error(OS_LOG_DEFAULT,"pong Microphone open failed 0x%x",kr);
        return kAudioHardwareNotRunningError;
    }
    mach_vm_address_t a=0;mach_vm_size_t n=0;
    kr=IOConnectMapMemory64(gConnection,0,mach_task_self(),&a,&n,kIOMapAnywhere|kIOMapReadOnly);
    const PongMicPCM *r=(const PongMicPCM *)(uintptr_t)a;
    if(kr||!a||n<sizeof(*r)||r->magic!=PongMicMagic||r->capacity!=PongMicFrames){
        os_log_error(OS_LOG_DEFAULT,"pong Microphone mapping failed 0x%x",kr);
        if(!kr&&a)IOConnectUnmapMemory64(gConnection,0,mach_task_self(),a);
        IOServiceClose(gConnection);gConnection=0;
        return kAudioHardwareNotRunningError;
    }
    // One mapping for the life of this driver host. Never unmap under IO.
    gPCM=r;
    return GET(r->online)?0:kAudioHardwareNotRunningError;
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
    os_log_error(OS_LOG_DEFAULT,"pong Microphone HAL initialized rc=%d timebase=%u/%u",rc,tb.numer,tb.denom);
    return 0; // StartIO retries a late open.
}
static const float kRangeDb=24;                         // from -24 to +24
static float clamp(float v){return !isfinite(v)||v<=0?0:v>1?1:v;}
static float toDb(float v){return kRangeDb*(2*clamp(v)-1);}
static float toScalar(float d){return clamp((d/kRangeDb+1)/2);}
static void updateLevel(void){gTarget=powf(10,toDb(gVolume)/20);}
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
    if((o==kMute&&s==kAudioBooleanControlPropertyValue)||(o==kInStream&&s==kAudioStreamPropertyIsActive)){
        if(size!=sizeof(UInt32))return kAudioHardwareBadPropertySizeError;
        pthread_mutex_lock(&gLock);
        UInt32 value=!!*(const UInt32 *)data;
        if(o==kMute)gMuted=value;else gActive=value;
        pthread_mutex_unlock(&gLock);
        notify(o,s,0);return 0;
    }
    if(o==kInStream && (s==kAudioStreamPropertyVirtualFormat||s==kAudioStreamPropertyPhysicalFormat)){
        if(size!=sizeof(AudioStreamBasicDescription))return kAudioHardwareBadPropertySizeError;
        const AudioStreamBasicDescription *f=data;
        return f->mSampleRate==kRate && f->mChannelsPerFrame==1 &&
            f->mBitsPerChannel==32 && f->mFormatID==kAudioFormatLinearPCM &&
            f->mBytesPerFrame==4 && f->mFramesPerPacket==1 && f->mBytesPerPacket==4 &&
            f->mFormatFlags==(kAudioFormatFlagIsFloat|kAudioFormatFlagsNativeEndian|kAudioFormatFlagIsPacked)?
            0:kAudioDeviceUnsupportedFormatError;
    }
    if(o==kDevice && s==kAudioDevicePropertyNominalSampleRate)
        return size==sizeof(Float64)&&*(const Float64 *)data==kRate?0:kAudioDeviceUnsupportedFormatError;
    return kAudioHardwareUnknownPropertyError;
}
static AudioStreamBasicDescription format(void) {
    AudioStreamBasicDescription f = {0};
    f.mSampleRate = kRate;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian | kAudioFormatFlagIsPacked;
    f.mBytesPerPacket = 4; f.mFramesPerPacket = 1; f.mBytesPerFrame = 4;
    f.mChannelsPerFrame = 1; f.mBitsPerChannel = 32;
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
           ((o == kInStream) && (a->mSelector == kAudioStreamPropertyVirtualFormat || a->mSelector == kAudioStreamPropertyPhysicalFormat ||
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
        if (scope != kAudioObjectPropertyScopeOutput) list[n++] = kInStream;
        if (scope != kAudioObjectPropertyScopeOutput) list[n++] = kMute;
        if (scope != kAudioObjectPropertyScopeOutput) list[n++] = kVolume;
    }
    return n;
}

static OSStatus propertyData(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 qs, const void *q, UInt32 inDataSize,
                             UInt32 *outDataSize, void *outData) {
    const AudioObjectPropertySelector s = a->mSelector;
    if (o==kDevice && a->mScope==kAudioObjectPropertyScopeOutput &&
        (s==kAudioDevicePropertyPreferredChannelsForStereo || s==kAudioDevicePropertyPreferredChannelLayout))
        return kAudioHardwareUnknownPropertyError;
    // Lists every object answers, empty here: custom properties ('cust'), and on the plug-in its boxes and clock devices. The audio
    // server's device manager reads them for each new device and drops a device whose answer is an unknown-property error (i525).
    if (o >= kPlugIn && o <= kMute && (s == kAudioObjectPropertyCustomPropertyInfoList || ((s == kAudioPlugInPropertyBoxList ||
        s == kAudioPlugInPropertyClockDeviceList) && o == kPlugIn) || ((s == 'taps') && o == kInStream))) {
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
        case kAudioObjectPropertyName: REPLY_STR("pong Microphone");
        case kAudioObjectPropertyManufacturer: REPLY_STR("UniXNU");
        case kAudioDevicePropertyDeviceUID: REPLY_STR(kDeviceUID);
        case kAudioDevicePropertyModelUID: REPLY_STR(kModelUID);
        case kAudioObjectPropertyModelName: REPLY_STR("pong Microphone");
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
            const PongMicPCM *r=gPCM;
            REPLY(UInt32, !r || GET(r->online));
        }
        case kAudioDevicePropertyDeviceIsRunning: REPLY(UInt32, gIoUsers > 0);
        case kAudioDevicePropertyDeviceCanBeDefaultDevice: REPLY(UInt32, a->mScope != kAudioObjectPropertyScopeOutput);
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice: REPLY(UInt32, 0);
        // An estimate for the converter and the DSP. The kernel's time line already has the 10 ms of a period in it.
        case kAudioDevicePropertyLatency: REPLY(UInt32, a->mScope == kAudioObjectPropertyScopeOutput ? 0 : kLatency);
        case kAudioDevicePropertySafetyOffset: REPLY(UInt32, a->mScope == kAudioObjectPropertyScopeOutput ? 0 : kSafety);
        case kAudioDevicePropertyNominalSampleRate: REPLY(Float64, kRate);
        case kAudioDevicePropertyAvailableNominalSampleRates: REPLY(AudioValueRange, ((AudioValueRange){kRate, kRate}));
        case kAudioDevicePropertyIsHidden: REPLY(UInt32, 0);
        case kAudioDevicePropertyZeroTimeStampPeriod: REPLY(UInt32, kZeroPeriod);
        case kAudioDevicePropertyClockIsStable: REPLY(UInt32, 1);
        // Raw: the zero time stamps are exact (one host clock), so smoothing only delays the audio server's view of them.
        case kAudioDevicePropertyClockAlgorithm: REPLY(UInt32, kAudioDeviceClockAlgorithmRaw);
        case kAudioDevicePropertyPreferredChannelsForStereo: {
            if (inDataSize < 2 * sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            ((UInt32 *)outData)[0] = 1; ((UInt32 *)outData)[1] = 1;
            *outDataSize = 2 * sizeof(UInt32); return 0;
        }
        case kAudioDevicePropertyPreferredChannelLayout: {
            const UInt32 bytes = (UInt32)(offsetof(AudioChannelLayout, mChannelDescriptions) + sizeof(AudioChannelDescription));
            if (inDataSize < bytes) return kAudioHardwareBadPropertySizeError;
            AudioChannelLayout *l = outData;
            memset(l, 0, bytes);
            l->mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions;
            l->mNumberChannelDescriptions = 1;
            l->mChannelDescriptions[0].mChannelLabel = kAudioChannelLabel_Mono;
            *outDataSize = bytes; return 0;
        }
        case kAudioObjectPropertyOwnedObjects:
        case kAudioDevicePropertyStreams:
        case kAudioObjectPropertyControlList: {
            AudioObjectID list[3];
            UInt32 n = objects(kDevice, a->mScope, list), out = 0;
            for (UInt32 i = 0; i < n; ++i) {
                if (s == kAudioDevicePropertyStreams && list[i] != kInStream) continue;
                if (s == kAudioObjectPropertyControlList && list[i] == kInStream) continue;
                if ((out + 1) * sizeof(AudioObjectID) > inDataSize) break;
                ((AudioObjectID *)outData)[out++] = list[i];
            }
            *outDataSize = out * (UInt32)sizeof(AudioObjectID); return 0;
        }
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kInStream: {
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioStreamClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kDevice);
        case kAudioObjectPropertyName: REPLY_STR("pong Microphone");
        case kAudioObjectPropertyOwnedObjects: *outDataSize = 0; return 0;
        case kAudioStreamPropertyIsActive: REPLY(UInt32, gActive);
        case kAudioStreamPropertyDirection: REPLY(UInt32, 1);
        case kAudioStreamPropertyTerminalType: REPLY(UInt32, kAudioStreamTerminalTypeMicrophone);
        case kAudioStreamPropertyStartingChannel: REPLY(UInt32, 1);
        case kAudioStreamPropertyLatency: REPLY(UInt32, 0);
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat: REPLY(AudioStreamBasicDescription, format());
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats: {
            AudioStreamRangedDescription r = {format(), {kRate, kRate}};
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
        case kAudioControlPropertyScope: REPLY(AudioObjectPropertyScope, kAudioObjectPropertyScopeInput);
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
        case kAudioControlPropertyScope: REPLY(AudioObjectPropertyScope, kAudioObjectPropertyScopeInput);
        case kAudioControlPropertyElement: REPLY(AudioObjectPropertyElement, kAudioObjectPropertyElementMain);
        case kAudioLevelControlPropertyScalarValue: REPLY(Float32, gVolume);
        case kAudioLevelControlPropertyDecibelValue: REPLY(Float32, toDb(gVolume));
        case kAudioLevelControlPropertyDecibelRange: REPLY(AudioValueRange, ((AudioValueRange){-kRangeDb, kRangeDb}));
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
        // The kernel answers at once. The hardware needs a third of a second more, and until then the ring gives silence.
        uint64_t start[2]={0,0};
        uint32_t n=2;
        r=connectService();
        if(!r && (IOConnectCallScalarMethod(gConnection,PongMicStart,NULL,0,start,&n) || n!=2))r=kAudioHardwareNotRunningError;
        if(!r){
            gOrigin=start[0];
            gSeed=start[1];
            gGain=0;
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
    if(gIoUsers && !--gIoUsers && IOConnectCallScalarMethod(gConnection,PongMicStop,NULL,0,NULL,NULL))r=kAudioHardwareNotRunningError;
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
    *will=op==kAudioServerPlugInIOOperationReadInput;
    *inPlace=true;
    return 0;
}
static OSStatus BeginIOOperation(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client,
    UInt32 op, UInt32 frames, const AudioServerPlugInIOCycleInfo *info){return 0;}

// The frames of [at, at+frames) that the ring has, silence for all others. No locks, IOKit, file access, allocation or logging here.
static void copy(const PongMicPCM *r,int64_t at,UInt32 frames,float *out){
    memset(out,0,frames*sizeof *out);
    if(!r||!GET(r->online)||GET(r->seed)!=(uint32_t)gSeed){gGain=0;return;}
    const int64_t head=(int64_t)GET(r->head);
    float gain=gGain;
    const float target=gMuted||!gActive?0:gTarget,step=1.0f/480;
    for(UInt32 i=0;i<frames;++i){
        const int64_t n=at+i;
        if(n<0||n>=head||n<head-PongMicFrames)continue;
        gain+=target-gain>step?step:gain-target>step?-step:target-gain;
        const float x=r->mono[n&(PongMicFrames-1)]*(gain/32768);
        out[i]=x>1?1:x< -1?-1:x;
    }
    gGain=gain;
    // A new start, or a reader so late that the writer has come round: this was not the sound of that time.
    atomic_thread_fence(memory_order_acquire);
    if(GET(r->seed)!=(uint32_t)gSeed||at<(int64_t)GET(r->head)-PongMicFrames)memset(out,0,frames*sizeof *out);
}
static OSStatus DoIOOperation(AudioServerPlugInDriverRef d,AudioObjectID o,AudioObjectID stream,
    UInt32 client,UInt32 op,UInt32 frames,const AudioServerPlugInIOCycleInfo *info,void *main,void *secondary){
    if(o!=kDevice||stream!=kInStream)return kAudioHardwareBadObjectError;
    if(op!=kAudioServerPlugInIOOperationReadInput)return kAudioHardwareUnsupportedOperationError;
    if(!info||(!main&&frames)||frames>PongMicFrames)return kAudioHardwareIllegalOperationError;
    if(!gIoUsers)return kAudioHardwareNotRunningError;
    copy(gPCM,(int64_t)floor(info->mInputTime.mSampleTime+0.5),frames,main);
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

__attribute__((visibility("default"))) void *PongMicrophone_Create(CFAllocatorRef allocator, CFUUIDRef type) {
    (void)allocator;
    if (!type || !CFEqual(type, kAudioServerPlugInTypeUUID)) return NULL;
    return &gInterfacePtr;
}
