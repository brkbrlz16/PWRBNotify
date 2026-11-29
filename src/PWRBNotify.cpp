#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <IOKit/hid/IOHIDEventService.h>
#include <libkern/OSAtomic.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/libkern.h>
#include "VoodooGPIO.hpp"      /* exact copy from your fork (+ linuxirq.h) */

#ifndef PWRB_IRQ_ONLY
#define PWRB_IRQ_ONLY 1        /* 1 = interrupt-only, 0 = shadow mode (always polling) */
#endif

#define GPIO_BASE    0xFED81500ULL
#define GPIO_LEN     0x400
#define TICK_MS      20
#define STABLE       2
#define QUIET_TICKS  5          /* 100 ms of idle ends a burst */
#define PIN_NO       0
#define INT_EN_BIT   (1u << 11)
#define INT_MASK_BIT (1u << 12)

class PWRBNotify : public IOHIDEventService {
    OSDeclareDefaultStructors(PWRBNotify)

    IOWorkLoop           *wl    = nullptr;
    IOTimerEventSource   *timer = nullptr;
    IOACPIPlatformDevice *dev   = nullptr;
    IOMemoryDescriptor   *md    = nullptr;
    IOMemoryMap          *mm    = nullptr;
    volatile uint32_t    *regs  = nullptr;
    uint32_t ticks = 0, prev0 = 0, state = 1, cand = 0, pressTick = 0;
    uint32_t presses = 0, releases = 0, dispatches = 0, lastHoldMs = 0;

    VoodooGPIO *gpio = nullptr;
    volatile SInt32 irqCount = 0;
    volatile bool irqFired = false;
    volatile uint32_t regAtIrq = 0;
    uint32_t regArmed = 0;
    bool irqReady = false, irqGaveUp = false, burst = false;
    uint32_t quiet = 0, gpioTries = 0, bursts = 0, rearms = 0, rearmFails = 0;
    const char *irqStatus = "waiting for VoodooGPIO";

    static void tick(OSObject *owner, IOTimerEventSource *sender);
    void onTick(IOTimerEventSource *sender);
    void edge(bool pressed);
    void publish();
    void publishIdentity();
    void gpioIrq(void *refcon, IOService *nub, int source);
    bool trySetupIrq();
    void rearm();

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;

    virtual UInt32 getPrimaryUsagePage() { return 0x0C; }
    virtual UInt32 getPrimaryUsage()     { return 0x01; }
    virtual UInt32 getReportInterval()   { return 18000; }
};

#define super IOHIDEventService
OSDefineMetaClassAndStructors(PWRBNotify, IOHIDEventService)

void PWRBNotify::tick(OSObject *owner, IOTimerEventSource *sender)
{
    static_cast<PWRBNotify *>(owner)->onTick(sender);
}

void PWRBNotify::publishIdentity()
{
    setProperty("PrimaryUsagePage", 0x0C, 32);
    setProperty("PrimaryUsage", 0x01, 32);
    setProperty("ReportInterval", 18000, 32);
    setProperty("HIDServiceGlobalModifiersUsage", 2, 32);
    setProperty("PressCountTrackingEnabled", true);
    setProperty("PressCountDoublePressTimeout", 300000, 32);
    setProperty("PressCountTriplePressTimeout", 600000, 32);
    setProperty("power-button-usagepage", 0x0C, 32);
    setProperty("power-button-usage", 0x30, 32);
    setProperty("Built-In", true);

    OSArray *pairs = OSArray::withCapacity(1);
    OSDictionary *pair = OSDictionary::withCapacity(2);
    OSNumber *page = OSNumber::withNumber(0x0C, 32);
    OSNumber *usage = OSNumber::withNumber(1, 32);
    if (pairs && pair && page && usage) {
        pair->setObject("DeviceUsagePage", page);
        pair->setObject("DeviceUsage", usage);
        pairs->setObject(pair);
        setProperty("DeviceUsagePairs", pairs);
    }
    if (page) page->release();
    if (usage) usage->release();
    if (pair) pair->release();
    if (pairs) pairs->release();
}

void PWRBNotify::publish()
{
    char b[16];
    snprintf(b, sizeof(b), "%08x", prev0);
    setProperty("pin0", b);
    if (regs) {
        snprintf(b, sizeof(b), "%08x", regs[0xFC / 4]);
        setProperty("int-master", b);
        snprintf(b, sizeof(b), "%08x", regs[0x2F8 / 4]);
        setProperty("int-status0", b);
    }
    snprintf(b, sizeof(b), "%08x", regArmed);
    setProperty("reg-armed", b);
    snprintf(b, sizeof(b), "%08x", regAtIrq);
    setProperty("reg-at-irq", b);

    setProperty("mode", PWRB_IRQ_ONLY ? "irq" : "shadow");
    setProperty("irq-status", irqStatus);
    setProperty("irq-ready", (unsigned long long)(irqReady ? 1 : 0), 32);
    setProperty("irq-count", (unsigned long long)irqCount, 32);
    setProperty("irq-bursts", (unsigned long long)bursts, 32);
    setProperty("irq-rearms", (unsigned long long)rearms, 32);
    setProperty("irq-rearm-fails", (unsigned long long)rearmFails, 32);
    setProperty("ticks", (unsigned long long)ticks, 32);
    setProperty("presses", (unsigned long long)presses, 32);
    setProperty("releases", (unsigned long long)releases, 32);
    setProperty("dispatches", (unsigned long long)dispatches, 32);
    setProperty("last-hold-ms", (unsigned long long)lastHoldMs, 32);
}

void PWRBNotify::edge(bool pressed)
{
    if (pressed) { presses++; pressTick = ticks; }
    else         { releases++; lastHoldMs = (ticks - pressTick) * TICK_MS; }

    AbsoluteTime ts;
    clock_get_uptime(reinterpret_cast<uint64_t *>(&ts));
    dispatchKeyboardEvent(ts, 0x0C, 0x30, pressed ? 1 : 0, 0);
    dispatches++;
    publish();
}

/* Interrupt context: no logging, no locks, no property writes. */
void PWRBNotify::gpioIrq(void *, IOService *, int)
{
    if (regs) regAtIrq = regs[PIN_NO];
    OSIncrementAtomic(&irqCount);
    irqFired = true;
    if (timer) timer->setTimeoutMS(1);
}

void PWRBNotify::rearm()
{
    if (!gpio || !irqReady) return;
    rearms++;
    if (gpio->enableInterrupt(PIN_NO) != kIOReturnSuccess) rearmFails++;
    if (regs) regArmed = regs[PIN_NO];
}

bool PWRBNotify::trySetupIrq()
{
    gpioTries++;

    OSDictionary *match = IOService::serviceMatching("VoodooGPIO");
    if (!match) return false;
    IOService *svc = IOService::waitForMatchingService(match, 20000000ULL);
    match->release();

    if (!svc) {
        if (gpioTries >= 120) { irqGaveUp = true; irqStatus = "VoodooGPIO not found"; }
        return false;
    }
    if (!svc->metaCast("VoodooGPIOAMD")) {
        irqGaveUp = true;
        irqStatus = "VoodooGPIO is not the AMD variant";
        svc->release();
        return false;
    }

    /* Bounded test that pin 0's enable/mask bits stick, so the driver's
       unbounded wait loop in enableInterrupt() cannot hang the machine. */
    uint32_t both = INT_EN_BIT | INT_MASK_BIT;
    uint32_t orig = regs[PIN_NO];
    regs[PIN_NO] = orig | both;
    bool ok = false;
    for (int i = 0; i < 2000; i++) {
        if ((regs[PIN_NO] & both) == both) { ok = true; break; }
        IODelay(1);
    }
    regs[PIN_NO] = orig;
    if (!ok) {
        irqGaveUp = true;
        irqStatus = "pin 0 enable bit does not stick";
        svc->release();
        return false;
    }

    VoodooGPIO *g = static_cast<VoodooGPIO *>(svc);
    g->setInterruptTypeForPin(PIN_NO, IRQ_TYPE_LEVEL_LOW);

    IOReturn r = g->registerInterrupt(PIN_NO, this,
        OSMemberFunctionCast(IOInterruptAction, this, &PWRBNotify::gpioIrq), nullptr);
    if (r != kIOReturnSuccess) {
        irqGaveUp = true;
        irqStatus = "registerInterrupt failed";
        setProperty("irq-reg-ret", (unsigned long long)(uint32_t)r, 32);
        svc->release();
        return false;
    }

    r = g->enableInterrupt(PIN_NO);
    if (r != kIOReturnSuccess) {
        g->unregisterInterrupt(PIN_NO);
        irqGaveUp = true;
        irqStatus = "enableInterrupt failed";
        setProperty("irq-en-ret", (unsigned long long)(uint32_t)r, 32);
        svc->release();
        return false;
    }

    if (regs) regArmed = regs[PIN_NO];
    gpio = g;               /* keeps the reference from waitForMatchingService */
    irqReady = true;
    irqStatus = "armed";
    return true;
}

void PWRBNotify::onTick(IOTimerEventSource *sender)
{
    ticks++;
    if (ticks == 1 || ticks == 25) publishIdentity();

    if (regs) {
        uint32_t v = regs[0];
        prev0 = v;
        uint32_t lvl = (v >> 16) & 1;            /* 1 = idle, 0 = pressed */
        if (lvl != state) {
            if (++cand >= STABLE) {
                state = lvl;
                cand = 0;
                edge(lvl == 0);
            }
        } else {
            cand = 0;
        }
    }

    if (!irqReady && !irqGaveUp && regs && ticks >= 100 && (ticks % 50) == 0) {
        if (trySetupIrq() && (state == 0 || cand != 0)) {
            burst = true; quiet = 0; bursts++;   /* button already down */
        }
        publish();
    }

    bool keepPolling = true;
    if (irqReady) {
        if (irqFired) {
            irqFired = false;
            if (!burst) { burst = true; bursts++; }
            quiet = 0;
        }
        if (burst) {
            bool busy = (state == 0) || (cand != 0);
            if (busy) quiet = 0; else quiet++;
            if (quiet >= QUIET_TICKS) {
                burst = false;
                rearm();
                if (((regs[0] >> 16) & 1) == 0) {   /* pressed while re-arming */
                    burst = true; bursts++; quiet = 0;
                }
                publish();
            }
        }
#if PWRB_IRQ_ONLY
        keepPolling = burst;
#endif
    }

    if (keepPolling) sender->setTimeoutMS(TICK_MS);
}

bool PWRBNotify::start(IOService *provider)
{
    dev = OSDynamicCast(IOACPIPlatformDevice, provider);
    if (!dev) return false;

    setProperty("build", "diag7");
    publishIdentity();

    md = IOMemoryDescriptor::withPhysicalAddress(GPIO_BASE, GPIO_LEN, kIODirectionOutIn);
    if (md) mm = md->map(kIOMapInhibitCache);
    if (mm) regs = reinterpret_cast<volatile uint32_t *>(mm->getVirtualAddress());
    setProperty("gpio-mapped", (unsigned long long)(regs ? 1 : 0), 32);
    if (regs) { prev0 = regs[0]; state = (prev0 >> 16) & 1; }

    if (!super::start(provider))
        return false;

    publishIdentity();

    wl = IOWorkLoop::workLoop();
    timer = IOTimerEventSource::timerEventSource(this, &PWRBNotify::tick);
    if (!wl || !timer || wl->addEventSource(timer) != kIOReturnSuccess)
        return false;

    publish();
    timer->setTimeoutMS(TICK_MS);
    return true;
}

void PWRBNotify::stop(IOService *provider)
{
    irqReady = false;
    if (gpio) {
        gpio->unregisterInterrupt(PIN_NO);
        gpio->release();
        gpio = nullptr;
    }
    if (timer) {
        timer->cancelTimeout();
        if (wl) wl->removeEventSource(timer);
        timer->release();
        timer = nullptr;
    }
    if (wl) { wl->release(); wl = nullptr; }
    if (mm) { mm->release(); mm = nullptr; }
    if (md) { md->release(); md = nullptr; }
    super::stop(provider);
}
