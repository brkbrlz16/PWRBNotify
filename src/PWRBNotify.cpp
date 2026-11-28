#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>

#define GPIO_BASE    0xFED81500ULL
#define GPIO_LEN     0x400
#define PIN          0
#define TICK_MS      20
#define RUN_TICKS    (120000 / TICK_MS)
#define NOTIFY_TICK  (90000 / TICK_MS)
#define BEAT_TICKS   (10000 / TICK_MS)

class PWRBNotify : public IOService {
    OSDeclareDefaultStructors(PWRBNotify)

    IOWorkLoop           *wl    = nullptr;
    IOTimerEventSource   *timer = nullptr;
    IOACPIPlatformDevice *dev   = nullptr;
    IOMemoryDescriptor   *md    = nullptr;
    IOMemoryMap          *mm    = nullptr;
    volatile uint32_t    *regs  = nullptr;
    uint32_t              ticks = 0;
    uint32_t              last  = 0xFFFFFFFF;

    static void tick(OSObject *owner, IOTimerEventSource *sender);
    void onTick(IOTimerEventSource *sender);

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

void PWRBNotify::onTick(IOTimerEventSource *sender)
{
    ticks++;

    if (regs) {
        uint32_t v = regs[PIN];
        if (v != last) {
            IOLog("PWRBNotify: t=%ums pin%d=0x%08x level=%u intsts=%u wakests=%u\n",
                  ticks * TICK_MS, PIN, v, (v >> 16) & 1, (v >> 28) & 1, (v >> 29) & 1);
            last = v;
        }
    }

    if (ticks % BEAT_TICKS == 0)
        IOLog("PWRBNotify: alive t=%ums\n", ticks * TICK_MS);

    if (ticks == NOTIFY_TICK) {
        IOReturn r = dev->evaluateObject("PBNT");
        IOLog("PWRBNotify: PBNT returned 0x%x\n", r);
    }

    if (ticks < RUN_TICKS)
        sender->setTimeoutMS(TICK_MS);
    else
        IOLog("PWRBNotify: polling finished\n");
}

bool PWRBNotify::start(IOService *provider)
{
    if (!super::start(provider))
        return false;

    dev = OSDynamicCast(IOACPIPlatformDevice, provider);
    if (!dev) {
        IOLog("PWRBNotify: provider is not IOACPIPlatformDevice\n");
        return false;
    }

    md = IOMemoryDescriptor::withPhysicalAddress(GPIO_BASE, GPIO_LEN, kIODirectionOutIn);
    if (md) mm = md->map(kIOMapInhibitCache);
    if (mm) regs = reinterpret_cast<volatile uint32_t *>(mm->getVirtualAddress());
    if (regs) {
        last = regs[PIN];
        IOLog("PWRBNotify: mapped GPIO, pin%d initial=0x%08x\n", PIN, last);
    } else {
        IOLog("PWRBNotify: GPIO map FAILED\n");
    }

    wl = IOWorkLoop::workLoop();
    timer = IOTimerEventSource::timerEventSource(this, &PWRBNotify::tick);
    if (!wl || !timer || wl->addEventSource(timer) != kIOReturnSuccess) {
        IOLog("PWRBNotify: failed to set up timer\n");
        return false;
    }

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
