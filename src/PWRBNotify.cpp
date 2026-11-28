#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <IOKit/hid/IOHIDEventService.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/libkern.h>

#define GPIO_BASE 0xFED81500ULL
#define GPIO_LEN  0x400
#define TICK_MS   20
#define STABLE    2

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

    static void tick(OSObject *owner, IOTimerEventSource *sender);
    void onTick(IOTimerEventSource *sender);
    void edge(bool pressed);
    void publish();
    void publishIdentity();

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;

    /* Identity getters. Intentionally no 'override': if the base class
       declares them they override, otherwise they are harmless. */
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
    if ((ticks % 50) == 0) publish();
    sender->setTimeoutMS(TICK_MS);
}

bool PWRBNotify::start(IOService *provider)
{
    dev = OSDynamicCast(IOACPIPlatformDevice, provider);
    if (!dev) return false;

    setProperty("build", "diag5");
    publishIdentity();

    md = IOMemoryDescriptor::withPhysicalAddress(GPIO_BASE, GPIO_LEN, kIODirectionOutIn);
    if (md) mm = md->map(kIOMapInhibitCache);
    if (mm) regs = reinterpret_cast<volatile uint32_t *>(mm->getVirtualAddress());
    setProperty("gpio-mapped", (unsigned long long)(regs ? 1 : 0), 32);
    if (regs) { prev0 = regs[0]; state = (prev0 >> 16) & 1; }

    if (!super::start(provider))
        return false;

    publishIdentity();   /* base start() may have reset them */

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
