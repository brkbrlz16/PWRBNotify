#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>

class PWRBNotify : public IOService {
    OSDeclareDefaultStructors(PWRBNotify)

    IOWorkLoop           *wl    = nullptr;
    IOTimerEventSource   *timer = nullptr;
    IOACPIPlatformDevice *dev   = nullptr;

    static void fire(OSObject *owner, IOTimerEventSource *sender);

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
};

#define super IOService
OSDefineMetaClassAndStructors(PWRBNotify, IOService)

void PWRBNotify::fire(OSObject *owner, IOTimerEventSource *)
{
    auto self = static_cast<PWRBNotify *>(owner);
    IOReturn r = self->dev->evaluateObject("PBNT");
    IOLog("PWRBNotify: PBNT returned 0x%x\n", r);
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

    wl = IOWorkLoop::workLoop();
    timer = IOTimerEventSource::timerEventSource(this, &PWRBNotify::fire);
    if (!wl || !timer || wl->addEventSource(timer) != kIOReturnSuccess) {
        IOLog("PWRBNotify: failed to set up timer\n");
        return false;
    }

    IOLog("PWRBNotify: started, calling PBNT in 30 s\n");
    timer->setTimeoutMS(30000);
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
    if (wl) {
        wl->release();
        wl = nullptr;
    }
    super::stop(provider);
}
