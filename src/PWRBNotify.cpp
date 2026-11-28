#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <libkern/libkern.h>

#define GPIO_BASE  0xFED81500ULL
#define GPIO_LEN   0x400
#define TICK_MS    10
#define RUN_TICKS  (3600000 / TICK_MS)   /* 1 hour */

class PWRBNotify : public IOService {
    OSDeclareDefaultStructors(PWRBNotify)

    IOWorkLoop           *wl    = nullptr;
    IOTimerEventSource   *timer = nullptr;
    IOACPIPlatformDevice *dev   = nullptr;
    IOMemoryDescriptor   *md    = nullptr;
    IOMemoryMap          *mm    = nullptr;
    volatile uint32_t    *regs  = nullptr;
    uint32_t ticks = 0, prev0 = 0, pressTick = 0;
    uint32_t presses = 0, releases = 0, pbntCalls = 0, pbntRet = 0, lastHoldMs = 0;

    static void tick(OSObject *owner, IOTimerEventSource *sender);
    void onTick(IOTimerEventSource *sender);
    void publish();

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
};

#define super IOService
OSDefineMetaClassAndStructors(PWRBNotify, IOService)

void PWRBNotify::tick(OSObject *owner, IOTimerEventSource *sender)
{
    static_cast<PWRBNotify *>(owner)->onTick(sender);
}

void PWRBNotify::publish()
{
    char b[16];
    snprintf(b, sizeof(b), "%08x", prev0);
    setProperty("pin0", b);
    setProperty("ticks", (unsigned long long)ticks, 32);
    setProperty("presses", (unsigned long long)presses, 32);
    setProperty("releases", (unsigned long long)releases, 32);
    setProperty("last-hold-ms", (unsigned long long)lastHoldMs, 32);
    setProperty("pbnt-calls", (unsigned long long)pbntCalls, 32);
    setProperty("pbnt-ret", (unsigned long long)pbntRet, 32);
}

void PWRBNotify::onTick(IOTimerEventSource *sender)
{
    ticks++;
    bool changed = false;

    if (regs) {
        uint32_t v = regs[0];
        uint32_t lvl = (v >> 16) & 1, plvl = (prev0 >> 16) & 1;
        if (lvl != plvl) {
            if (!lvl) {                       /* pressed (level went low) */
                presses++;
                pressTick = ticks;
                pbntRet = (uint32_t)dev->evaluateObject("PBNT");
                pbntCalls++;
            } else {                          /* released */
                releases++;
                lastHoldMs = (ticks - pressTick) * TICK_MS;
            }
            changed = true;
        }
        prev0 = v;
    }

    if (changed || (ticks % 100) == 0)
        publish();

    if (ticks < RUN_TICKS)
        sender->setTimeoutMS(TICK_MS);
    else
        setProperty("done", "polling finished");
}

bool PWRBNotify::start(IOService *provider)
{
    if (!super::start(provider))
        return false;

    setProperty("build", "diag3");

    dev = OSDynamicCast(IOACPIPlatformDevice, provider);
    if (!dev) return false;

    md = IOMemoryDescriptor::withPhysicalAddress(GPIO_BASE, GPIO_LEN, kIODirectionOutIn);
    if (md) mm = md->map(kIOMapInhibitCache);
    if (mm) regs = reinterpret_cast<volatile uint32_t *>(mm->getVirtualAddress());
    setProperty("gpio-mapped", (unsigned long long)(regs ? 1 : 0), 32);
    if (regs) prev0 = regs[0];

    wl = IOWorkLoop::workLoop();
    timer = IOTimerEventSource::timerEventSource(this, &PWRBNotify::tick);
    if (!wl || !timer || wl->addEventSource(timer) != kIOReturnSuccess)
        return false;

    publish();
    timer->setTimeoutMS(TICK_MS);
    registerService();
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
