#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <libkern/libkern.h>

#define GPIO_BASE    0xFED81500ULL
#define GPIO_LEN     0x400
#define NREG         (GPIO_LEN / 4)
#define TICK_MS      20
#define RUN_TICKS    (900000 / TICK_MS)   /* 15 min */
#define NOTIFY_TICK  (90000 / TICK_MS)    /* PBNT at 90 s */
#define SBUF         4096
#define HN           8

class PWRBNotify : public IOService {
    OSDeclareDefaultStructors(PWRBNotify)

    IOWorkLoop           *wl    = nullptr;
    IOTimerEventSource   *timer = nullptr;
    IOACPIPlatformDevice *dev   = nullptr;
    IOMemoryDescriptor   *md    = nullptr;
    IOMemoryMap          *mm    = nullptr;
    volatile uint32_t    *regs  = nullptr;
    char                 *sbuf  = nullptr;
    uint32_t              ticks = 0;
    uint32_t              pbntCalls = 0;
    uint32_t              prev[NREG];
    uint16_t              cnt[NREG];
    char                  p0h[HN][40];
    uint32_t              p0n = 0;
    bool                  dirty = false;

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
    if (!sbuf) return;
    setProperty("ticks", (unsigned long long)ticks, 32);
    setProperty("pbnt-calls", (unsigned long long)pbntCalls, 32);

    if (regs) {
        snprintf(sbuf, SBUF, "%08x", prev[0]);
        setProperty("pin0", sbuf);

        int n = 0;
        sbuf[0] = 0;
        for (uint32_t i = 0; i < NREG && n < SBUF - 16; i++)
            if (cnt[i])
                n += snprintf(sbuf + n, SBUF - n, "%x:%u ", i, cnt[i]);
        setProperty("chg", sbuf);

        n = 0;
        sbuf[0] = 0;
        uint32_t cntShown = p0n < HN ? p0n : HN;
        for (uint32_t k = 0; k < cntShown; k++) {
            uint32_t idx = (p0n - cntShown + k) % HN;
            n += snprintf(sbuf + n, SBUF - n, "[%s] ", p0h[idx]);
        }
        setProperty("p0hist", sbuf);
    }
}

void PWRBNotify::onTick(IOTimerEventSource *sender)
{
    ticks++;

    if (regs) {
        for (uint32_t i = 0; i < NREG; i++) {
            uint32_t v = regs[i];
            if (v != prev[i]) {
                if (cnt[i] < 0xFFFF) cnt[i]++;
                if (i == 0) {
                    snprintf(p0h[p0n % HN], sizeof(p0h[0]), "t=%ums %08x>%08x",
                             ticks * TICK_MS, prev[0], v);
                    p0n++;
                }
                prev[i] = v;
                dirty = true;
            }
        }
    }

    if (ticks == NOTIFY_TICK) {
        IOReturn r = dev->evaluateObject("PBNT");
        pbntCalls++;
        setProperty("pbnt-ret", (unsigned long long)(uint32_t)r, 32);
        dirty = true;
    }

    if (dirty || (ticks % 25) == 0) {
        publish();
        dirty = false;
    }

    if (ticks < RUN_TICKS)
        sender->setTimeoutMS(TICK_MS);
    else
        setProperty("done", "polling finished");
}

bool PWRBNotify::start(IOService *provider)
{
    if (!super::start(provider))
        return false;

    setProperty("build", "diag2");

    dev = OSDynamicCast(IOACPIPlatformDevice, provider);
    if (!dev) return false;

    sbuf = (char *)IOMalloc(SBUF);
    if (!sbuf) return false;
    bzero(cnt, sizeof(cnt));
    bzero(prev, sizeof(prev));
    bzero(p0h, sizeof(p0h));

    md = IOMemoryDescriptor::withPhysicalAddress(GPIO_BASE, GPIO_LEN, kIODirectionOutIn);
    if (md) mm = md->map(kIOMapInhibitCache);
    if (mm) regs = reinterpret_cast<volatile uint32_t *>(mm->getVirtualAddress());
    setProperty("gpio-mapped", (unsigned long long)(regs ? 1 : 0), 32);
    if (regs)
        for (uint32_t i = 0; i < NREG; i++) prev[i] = regs[i];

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
    if (sbuf) { IOFree(sbuf, SBUF); sbuf = nullptr; }
    super::stop(provider);
}
