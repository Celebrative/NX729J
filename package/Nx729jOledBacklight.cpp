// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX OLED transport for the ShengBacklight service.
// Vendor sources: dsi_panel_update_backlight, dsi_ctrl_copy_and_pad_cmd and
// dsi_ctrl_hw_cmn_kickoff_fifo_command/reset_cmd_fifo in NX729J display-drivers.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSymbol.h>
#include <string.h>
#include <pexpert/pexpert.h>
#include "Nx729jOledProtocol.h"

extern "C" void sheng_als_notify_manual(int32_t nits_16_16);
extern "C" void sheng_als_notify_display(int active);
extern "C" void sheng_touch_display_power(bool on) __attribute__((weak_import));
extern "C" void boot_log_checkpoint(const char *) __attribute__((weak_import));

// Keep the original 16-slot diagnostic ABI. NX uses [0] service stage,
// [1] request count, [2] last completed DBV, [3:4] unavailable readback (-1),
// [5] transfer errors, [6] DSI status, [7] initial DSI_CTRL, [9] last error,
// [13] timeouts and [15] completed transfers. Unused I2C fields remain zero.
extern "C" {extern volatile int32_t native_backlight_stats[16];}
// The last brightness asked for: [0] level, [1] fade in milliseconds; [2] request timer runs, [3] fades begun from a request; [4] interrupts
// with no status bit set, [5] the last status an interrupt saw.
extern "C" {volatile int32_t native_backlight_request[6];}
// New upstream BootDiagExport.c publishes the KTZ8866 BL_EN shadow in this array; NX drives brightness through the OLED
// DSI command FIFO instead, so keep the shared diagnostic ABI present and zero.
extern "C" {volatile uint32_t native_backlight_bl_en[6] = {};}
extern "C" int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));


namespace {
constexpr uint32_t kMinNits=2,kMidNits=140,kMaxNits=500; // upstream slider scale, not a luminance measurement
constexpr uint32_t kMaxLevel=NX_OLED_MAX_DBV,kStepMs=16;
constexpr uint32_t kBootTestLevel = kMaxLevel / 3;
struct Window {IOMemoryMap *map;volatile uint32_t *va;};
Window gDsi={};
volatile uint64_t gRequest;
// Continuous clock tick when the display last turned on. CoreBrightness reads this to
// run iOS Auto-Lock; returning the live clock on every query reset its idle timer.
volatile uint64_t gDisplayOnTs;
uint32_t rd(uint32_t at){return gDsi.va[at/4];}
void wr(uint32_t at,uint32_t v){gDsi.va[at/4]=v;__asm__ volatile("dsb sy":::"memory");}
void fail(int step,int error){native_backlight_stats[9]=error;native_backlight_stats[0]=-step;}
void bump(int i){native_backlight_stats[i]=native_backlight_stats[i]+1;}
int nxWriteBrightness(uint32_t level){
 // Use the firmware's live command-mode host; no PHY/PLL/regulator programming.
 if(!gDsi.va||(rd(0x4)&5)!=5)return -19;
 const uint32_t dma=rd(0x3c),trigger=rd(0x84),pattern=rd(0x15c);
 if(pattern)return -16; // refuse an already owned command FIFO
 uint32_t words[2];nx_oled_brightness_packet(level,words);
 // Preserve interrupt enable bits; acknowledge only DMA-done, not DSI errors.
 const uint32_t masks=rd(0x110)&0xaaaaaaaaU;
 wr(0x110,masks|1u);
 wr(0x84,(trigger&~7u)|4u); // DMA software trigger, vendor trigger_map
 wr(0x15c,0x00030006u);
 wr(0x17c,words[0]);wr(0x17c,words[1]);
 wr(0x3c,(dma&~((1u<<31)|(1u<<30)))|(1u<<28)); // embedded, firmware LP/HS selection, single host
 wr(0x4c,8);wr(0x90,1);
 bool done=false;uint32_t status=0;
 for(unsigned us=0;us<5000;us+=10){status=rd(0x110);if(status&1u){done=true;break;}IODelay(10);}
 native_backlight_stats[6]=(int32_t)status;
 wr(0x110,masks|1u);wr(0x15c,0);wr(0x1ec,1);IODelay(1);wr(0x1ec,0);
 wr(0x3c,dma);wr(0x84,trigger);wr(0x15c,pattern);
 return done?0:-110;
}
}
#include "Nx729jPanelRefresh.cpp.inc"
class ShengBacklight : public IOService {
    OSDeclareDefaultStructors(ShengBacklight)
    IOWorkLoop *loop = nullptr;
    IOTimerEventSource *fade = nullptr, *request = nullptr;

    uint32_t level = 0, from = 0, to = 0, target = 0;
    uint32_t wakeLevel = 0;
    uint64_t bootFloorUntil = 0;
    bool displayOff = false, wakePending = false;
    uint64_t start = 0, period = 0;
    bool published = false;

    static uint64_t now() {return mach_absolute_time();}
    static uint64_t after(uint32_t ms) {uint64_t delta = 0; nanoseconds_to_absolutetime((uint64_t)ms * NSEC_PER_MSEC, &delta); return now() + delta;}

    // A brightness request on the work loop (setProperties arms this timer at once): the newest one asked for, if not yet taken.
    static void requestFired(OSObject *owner, IOTimerEventSource *) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);
        if (!self) return;
        native_backlight_request[2] = native_backlight_request[2] + 1;
        const uint64_t request = __atomic_exchange_n(&gRequest, 0ull, __ATOMIC_ACQUIRE);
        if (request >> 63) {native_backlight_request[3] = native_backlight_request[3] + 1; self->beginFade((uint32_t)(request >> 16) & 0xffff, (uint32_t)request & 0xffff);}
        if (__atomic_exchange_n(&self->wakePending, false, __ATOMIC_ACQ_REL) &&
            !__atomic_load_n(&self->displayOff, __ATOMIC_ACQUIRE) && !self->to && self->wakeLevel) {
            self->beginFade(self->wakeLevel, 0);
            self->publish(self->wakeLevel);
            IOLog("[display nx] OLED wake restored brightness %u\n", self->wakeLevel);
        }
    }
    int setLevel(uint32_t value) {
        target=value;
        int rc=nxWriteBrightness(value);
        if(rc){bump(5);native_backlight_stats[9]=rc;if(rc==-110)bump(13);}
        else{native_backlight_stats[2]=(int32_t)value;bump(15);}
        return rc;
    }
    static void fadeStep(OSObject *owner, IOTimerEventSource *sender) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);   // see impersonate()
        if (!self) return;
        const uint64_t elapsed = now() - self->start;
        uint32_t next = self->to;
        if (elapsed < self->period)
            next = (uint32_t)((int64_t)self->from + ((int64_t)self->to - (int64_t)self->from) * (int64_t)elapsed / (int64_t)self->period);
        if (next != self->level) {self->setLevel(next); self->level = next;}
        if (next != self->to) sender->setTimeoutMS(kStepMs);
    }
    // On the work loop: a fade from the level now shown to goal.
    void beginFade(uint32_t goal, uint32_t milliseconds) {
        if (goal) wakeLevel = goal;
        fade->cancelTimeout();
        from = level;
        to = goal;
        start = now();
        nanoseconds_to_absolutetime((uint64_t)milliseconds * NSEC_PER_MSEC, &period);
        fadeStep(this, fade);
    }
    void publish(uint32_t value) {
        OSDictionary *brightness = OSDictionary::withCapacity(3), *milliNits = OSDictionary::withCapacity(3), *parameters = OSDictionary::withCapacity(2);
        OSNumber *min = OSNumber::withNumber(0ULL, 32), *max = OSNumber::withNumber(kMaxLevel, 32), *current = OSNumber::withNumber(value, 32);
        OSNumber *minMilli = OSNumber::withNumber(kMinNits * 1000ULL, 32), *maxMilli = OSNumber::withNumber(kMaxNits * 1000ULL, 32);
        OSNumber *currentMilli = OSNumber::withNumber((uint64_t)value * kMaxNits * 1000 / kMaxLevel, 32);
        if (brightness && milliNits && parameters && min && max && current && minMilli && maxMilli && currentMilli) {
            brightness->setObject("min", min); brightness->setObject("max", max); brightness->setObject("value", current);
            milliNits->setObject("min", minMilli); milliNits->setObject("max", maxMilli); milliNits->setObject("value", currentMilli);
            parameters->setObject("brightness", brightness);
            // BrightnessControl takes the nits range and the current nits from here on iPadOS 27.
            parameters->setObject("BrightnessMilliNits", milliNits);
            setProperty("IODisplayParameters", parameters);
        }
        OSSafeReleaseNULL(min); OSSafeReleaseNULL(max); OSSafeReleaseNULL(current); OSSafeReleaseNULL(minMilli); OSSafeReleaseNULL(maxMilli);
        OSSafeReleaseNULL(currentMilli); OSSafeReleaseNULL(brightness); OSSafeReleaseNULL(milliNits); OSSafeReleaseNULL(parameters);
    }
    // CoreBrightness's Display.m fails without a marketing table (equally spaced slider samples, signed 16.16 nits), and without calibration
    // parameters it reads that table before loading it. Both describe the same range as BrightnessMilliNits. BrightnessControl takes the
    // product luminances from their own properties, not from the calibration dictionary: at zero the table rescales to infinity and every
    // slider position means the maximum.
    void publishCalibration() {
        const int32_t table[] = {(int32_t)(kMinNits << 16), (int32_t)(kMidNits << 16), (int32_t)(kMaxNits << 16)};
        if (OSData *marketing = OSData::withBytes(table, sizeof table)) {
            setProperty("backlight-marketing-table", marketing);
            marketing->release();
        }
        // LmaxProduct is read as 4 bytes of 16.16. LmidProduct and LminProduct take a number as it is; as data they would be read as a float.
        if (OSData *value = OSData::withBytes(&table[2], sizeof table[2])) {
            setProperty("LmaxProduct", value);
            value->release();
        }
        const struct {const char *key; uint32_t nits;} products[] = {{"LminProduct", kMinNits}, {"LmidProduct", kMidNits}};
        for (const auto &product : products) {
            if (OSNumber *value = OSNumber::withNumber(product.nits, 32)) {
                setProperty(product.key, value);
                value->release();
            }
        }
        OSDictionary *calibration = OSDictionary::withCapacity(6);
        if (!calibration) return;
        const struct {const char *key; uint32_t nits;} fields[] = {{"lMinProduct", kMinNits}, {"lMidProduct", kMidNits}, {"lMaxProduct", kMaxNits},
                                                                   {"lMinPanel", kMinNits}, {"lMidPanel", kMidNits}, {"lMaxPanel", kMaxNits}};
        for (const auto &field : fields) {
            if (OSNumber *number = OSNumber::withNumber((uint64_t)field.nits << 16, 32)) {
                calibration->setObject(field.key, number);
                number->release();
            }
        }
        setProperty("backlight-calibration-parameters", calibration);
        calibration->release();
    }
    // The service presents itself as AppleARMBacklight (AppleARMPlatform's class, loaded but without a device on this board): its
    // vtable is copied and getMetaClass (slot 7) answers that metaclass. IOObjectConformsTo and the sandbox both go through it: the
    // sandbox decides iokit-set-properties by walking getMetaClass's superclass chain by name, and backboardd's profile lets it set
    // the brightness keys on AppleARMBacklight only (int-275: "deny iokit-set-properties iokit-class:ShengBacklight property:FadePeriod").
    // AppleARMBacklight and IOService stay in that chain, so OSDynamicCast to IOService works; to ShengBacklight it does not, which is
    // why the event source actions cast statically. No loaded kext looks this class up (AppleSPU, AppleEmbeddedLightSensor and
    // AppleM68Buttons do, and are not part of this kernel), and the service is never freed.
    static inline const OSMetaClass *gAppleClass = nullptr;
    static inline bool gImpersonating = false;
    static const OSMetaClass *appleMetaClass(const OSMetaClassBase *) {return gAppleClass;}
    bool impersonate() {
        enum {kSlots = 320, kGetMetaClass = 7};
        const OSSymbol *name = OSSymbol::withCString("AppleARMBacklight");
        gAppleClass = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
        OSSafeReleaseNULL(name);
        if (!gAppleClass) return false;
#if __has_feature(ptrauth_calls)
        // arm64e: the vtable pointer and its entries are signed, so a copied vtable would not authenticate. getMetaClass itself
        // answers the AppleARMBacklight metaclass once this flag is set (its definition below the class).
        __atomic_store_n(&gImpersonating, true, __ATOMIC_RELEASE);
        return true;
#endif
        uintptr_t *copy = static_cast<uintptr_t *>(IOMalloc(kSlots * sizeof(uintptr_t)));
        if (!copy) return false;
        memcpy(copy, *reinterpret_cast<uintptr_t **>(this), kSlots * sizeof(uintptr_t));
        copy[kGetMetaClass] = reinterpret_cast<uintptr_t>(&appleMetaClass);
        __asm__ volatile("dmb ish" ::: "memory");
        *reinterpret_cast<uintptr_t **>(this) = copy;
        return true;
    }
    // Publish the original service/calibration ABI; unavailable DBV readback stays -1.
    void publishFirst() {
        published = true;
        const int32_t read = native_backlight_stats[3] > 0 ? native_backlight_stats[3] : native_backlight_stats[4];
        level = to = target = read > 0 ? (uint32_t)read : kMaxLevel / 2;
        // Diagnostic only. Write once on the work loop before publishing the service.
        // This is a DSI completion, not a measurement of panel luminance.
        unsigned test = 0;
        if (PE_parse_boot_argn("nx-oled-test", &test, sizeof(test)) && test == 1) {
            bootFloorUntil = after(60000);
            const int rc = setLevel(kBootTestLevel);
            if (!rc) level = to = kBootTestLevel;
            IOLog("[display nx] boot OLED DBV=%u result=%d\n", kBootTestLevel, rc);
        }
        wakeLevel = level;
        // CoreBrightness finds the backlight by backlight-control = true and takes it for the built-in display's only when
        // IOObjectConformsTo(service, "AppleARMBacklight") holds (CBDisplayContaineriOS findBacklight). Only for the built-in display
        // does CoreBrightness start the libEDR server (com.apple.libEDR.Notification) that QuartzCore's IOMFBServer sends to
        // synchronously once backlight-control makes CADeviceHasBacklight true. int-236 published backlight-control without the
        // conformance: the server never started, the send blocked with the display server lock held and the screen stopped updating.
        // sheng-backlight-control=0 leaves both out.
        uint32_t control = 1;
        PE_parse_boot_argn("sheng-backlight-control", &control, sizeof control);
        // backboardd's sandbox profile refuses FadePeriod on this service (int-276), and CoreBrightness sends it with every brightness:
        // the grant (patches/xnu/zzwb-native-sandbox-grant-set-properties.patch) lets backboardd alone set its properties, which
        // setProperties checks itself.
        if (control == 1 && impersonate()) {setProperty("NativeSandboxGrantProcess", "backboardd"); setProperty("backlight-control", true);}
        const bool impersonated = control == 1 && gAppleClass;
        publishCalibration();
        publish(level);
        const uint64_t bootTs = mach_continuous_time();
        __atomic_store_n(&gDisplayOnTs, bootTs, __ATOMIC_RELEASE);
        setProperty("displayOnContinuousTimestamp", (unsigned long long)bootTs, 64);
        registerService();
        native_backlight_stats[0] = impersonated ? 4 : 3;
    }
public:
    using IOService::copyProperty;
    OSObject *copyDisplayTimestamp() const {
        uint64_t ts = __atomic_load_n(&gDisplayOnTs, __ATOMIC_ACQUIRE);
        if (!ts) {
            ts = mach_continuous_time();
            __atomic_store_n(&gDisplayOnTs, ts, __ATOMIC_RELEASE);
        }
        return OSNumber::withNumber((unsigned long long)ts, 64);
    }
    OSObject *copyProperty(const char *aKey) const override {
        if (aKey && !strcmp(aKey, "displayOnContinuousTimestamp")) return copyDisplayTimestamp();
        return IOService::copyProperty(aKey);
    }
    OSObject *copyProperty(const OSSymbol *aKey) const override {
        if (aKey && !strcmp(aKey->getCStringNoCopy(), "displayOnContinuousTimestamp")) return copyDisplayTimestamp();
        return IOService::copyProperty(aKey);
    }
    // Sheng calls this from swap validation; keep the DSI transaction on the work loop.
    void displayState(bool on) {
        const bool wasOff = __atomic_exchange_n(&displayOff, !on, __ATOMIC_ACQ_REL);
        if (wasOff == !on) return;
        sheng_als_notify_display(on);
        if (&sheng_touch_display_power) sheng_touch_display_power(on);
        if (on) {
            const uint64_t wakeTs = mach_continuous_time();
            __atomic_store_n(&gDisplayOnTs, wakeTs, __ATOMIC_RELEASE);
            setProperty("displayOnContinuousTimestamp", (unsigned long long)wakeTs, 64);
            __atomic_store_n(&wakePending, true, __ATOMIC_RELEASE);
            request->setTimeoutUS(1);
        }
    }

    bool startBacklight() {
        loop=IOWorkLoop::workLoop();
        fade=IOTimerEventSource::timerEventSource(this,&ShengBacklight::fadeStep);
        request=IOTimerEventSource::timerEventSource(this,&ShengBacklight::requestFired);
        if(!loop||!fade||!request||loop->addEventSource(fade)||loop->addEventSource(request))return false;
        // Normal boots preserve firmware brightness until a CoreBrightness request.
        native_backlight_stats[3]=-1;native_backlight_stats[4]=-1;
        native_backlight_stats[0]=2;
        loop->runAction([](OSObject *o,void *,void *,void *,void *)->IOReturn {
            static_cast<ShengBacklight *>(o)->publishFirst();return kIOReturnSuccess;
        },this);
        return true;
    }
    // Level for signed 16.16 nits, proportional as the LED current is; a lit panel never rounds down to off.
    static uint32_t levelForNits(int32_t fixed) {
        if (fixed <= 0) return 0;
        const uint64_t scale = (uint64_t)kMaxNits << 16;
        const uint64_t scaled = ((uint64_t)fixed * kMaxLevel + scale / 2) / scale;
        return scaled < 1 ? 1 : scaled > kMaxLevel ? kMaxLevel : (uint32_t)scaled;
    }
    void queueBrightness(uint32_t goal, uint64_t milliseconds) {
        native_backlight_request[0] = (int32_t)goal;
        native_backlight_request[1] = (int32_t)milliseconds;
        // Keep the unmodified request in the log, including a request for zero.
        if (bootFloorUntil && now() < bootFloorUntil && goal < kBootTestLevel)
            goal = kBootTestLevel;
        // The timer hands the latest request to the work loop without blocking the caller.
        __atomic_store_n(&gRequest, 1ull << 63 | (uint64_t)goal << 16 | milliseconds, __ATOMIC_RELEASE);
        request->setTimeoutUS(1);
        publish(goal);
    }
    void applyAls(int32_t nits_16_16) {
        if (nits_16_16 > 0 && !__atomic_load_n(&displayOff, __ATOMIC_ACQUIRE))
            queueBrightness(levelForNits(nits_16_16), 300);
    }
    IOReturn setProperties(OSObject *properties) override {
        OSDictionary *dictionary = OSDynamicCast(OSDictionary, properties);
        if (!dictionary) return kIOReturnBadArgument;
        // iPadOS 27 sends signed 16.16 nits and ramps them itself (zero or less is the display going dark); iPadOS 17 sends a level and a
        // fade period in 16.16 seconds.
        uint32_t goal;
        uint64_t milliseconds = 0;
        if (OSNumber *nits = OSDynamicCast(OSNumber, dictionary->getObject("brightness-nits"))) {
            const int32_t requestedNits = (int32_t)nits->unsigned32BitValue();
            goal = levelForNits(requestedNits);
            if (requestedNits > 0) sheng_als_notify_manual(requestedNits);
        } else if (OSNumber *brightness = OSDynamicCast(OSNumber, dictionary->getObject("brightness"))) {
            OSNumber *fadePeriod = OSDynamicCast(OSNumber, dictionary->getObject("FadePeriod"));
            const int32_t requested = (int32_t)brightness->unsigned32BitValue();
            goal = requested < 0 ? 0 : (uint32_t)requested > kMaxLevel ? kMaxLevel : (uint32_t)requested;
            milliseconds = fadePeriod ? ((uint64_t)fadePeriod->unsigned32BitValue() * 1000) >> 16 : 0;
            if (milliseconds > 5000) milliseconds = 5000;
            if (goal) sheng_als_notify_manual((int32_t)(((uint64_t)goal * kMaxNits << 16) / kMaxLevel));
        } else {
            return kIOReturnSuccess;
        }
        bump(1);
        queueBrightness(goal, milliseconds);
        return kIOReturnSuccess;
    }
};
#if __has_feature(ptrauth_calls)
// OSDefineMetaClassAndStructors(ShengBacklight, IOService) with getMetaClass answering the AppleARMBacklight metaclass after impersonate().
ShengBacklight::MetaClass ShengBacklight::gMetaClass;
const OSMetaClass * const ShengBacklight::metaClass = &ShengBacklight::gMetaClass;
const OSMetaClass * const ShengBacklight::superClass = &IOService::gMetaClass;
ShengBacklight::ShengBacklight(const OSMetaClass *meta) : IOService(meta) {}
ShengBacklight::~ShengBacklight() {}
const OSMetaClass *ShengBacklight::getMetaClass() const
{
    return __atomic_load_n(&gImpersonating, __ATOMIC_ACQUIRE) && gAppleClass ? gAppleClass : &gMetaClass;
}
OSMetaClassConstructorInit(ShengBacklight, IOService, )
OSDefineDefaultStructors(ShengBacklight, IOService)
#else
OSDefineMetaClassAndStructors(ShengBacklight, IOService)
#endif

// New upstream shared hooks (AppleARMBacklight.cpp contracts). NX has no KTZ8866 I2C hub / FSA4480, and the OLED
// brightness path is unchanged by ShengPowerPolicy modes; these definitions give the shared
// callers the same no-op behavior as an absent hook while satisfying the kernel link's weak-import policy.
extern "C" int sheng_i2c_hub2_xfer(uint8_t addr, uint8_t reg, uint8_t *val, int is_write) {
 (void)addr; (void)reg; (void)val; (void)is_write; return -19;
}
extern "C" void sheng_backlight_policy_refresh(void) {}
static ShengBacklight *gBacklight;
extern "C" void sheng_backlight_set_als(int32_t nits_16_16) {
    if (ShengBacklight *backlight = __atomic_load_n(&gBacklight, __ATOMIC_ACQUIRE))
        backlight->applyAls(nits_16_16);
}
extern "C" uint64_t sheng_als_now_ms(void) {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / NSEC_PER_MSEC;
}
extern "C" void sheng_backlight_display(bool on) {
    if (ShengBacklight *backlight = __atomic_load_n(&gBacklight, __ATOMIC_ACQUIRE))
        backlight->displayState(on);
}
extern "C" void sheng_backlight_lid(bool closed) {(void)closed;}

extern "C" void sheng_backlight_start(void){
 if (&boot_log_checkpoint) boot_log_checkpoint("nx-oled: DSI map enter");
 IODeviceMemory *mem=IODeviceMemory::withRange(0xae94000,0x1000);
 gDsi.map=mem?mem->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;
 if(mem)mem->release();
 gDsi.va=gDsi.map?reinterpret_cast<volatile uint32_t *>(gDsi.map->getVirtualAddress()):nullptr;
 if(!gDsi.va){fail(1,-12);return;}
 native_backlight_stats[7]=(int32_t)rd(0x4);
 if((rd(0x4)&5)!=5){fail(2,-19);return;}
 if (&boot_log_checkpoint) boot_log_checkpoint("nx-oled: panel configure enter");
 nxPanelConfigure();
 if (&boot_log_checkpoint) boot_log_checkpoint("nx-oled: panel configure returned");
 ShengBacklight *backlight=OSTypeAlloc(ShengBacklight);
 if(!backlight||!backlight->init()||!backlight->attach(IOService::getPlatform())||!backlight->startBacklight()){
  if(backlight)backlight->release();fail(3,-19);return;
 }
 // Keep the published service alive for the lifetime of the swap callback.
 __atomic_store_n(&gBacklight, backlight, __ATOMIC_RELEASE);
}
