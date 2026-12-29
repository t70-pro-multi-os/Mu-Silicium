// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "T70Platform.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pwr_mgt/IOPM.h>

class MH248 : public IOService {
  OSDeclareDefaultStructors(MH248)
  IOWorkLoop *loop = nullptr;
  IOTimerEventSource *timer = nullptr;
  bool closed = false;
  bool changing = false;

  bool sample(bool &level)
  {
    auto *gpio = getProvider();
    unsigned pin = 0;
    return gpio && gpio->callPlatformFunction("T70ReadGPIOInput", false, &pin, &level,
                                               nullptr, nullptr) == kIOReturnSuccess;
  }

  void publishLevel(bool high)
  {
    closed = high; // Stock hall_far_gpvalue is zero.
    setProperty(kAppleClamshellStateKey, high);
    IOLog("MH248: cover %s\n", high ? "closed" : "open");
  }

  static void poll(OSObject *owner, IOTimerEventSource *source)
  {
    auto *self = OSDynamicCast(MH248, owner);
    if (!self || self->isInactive()) return;
    bool level;
    if (!self->sample(level) || level == self->closed) {
      self->changing = false;
    } else if (!self->changing) {
      self->changing = true;
    } else {
      self->changing = false;
      self->publishLevel(level);
      self->messageClients(kIOPMMessageClamshellStateChange,
          reinterpret_cast<void *>(static_cast<uintptr_t>(level ? kClamshellStateBit : 0)));
    }
    source->setTimeoutMS(20);
  }

public:
  bool start(IOService *provider) override
  {
    auto *controller = provider->getProvider();
    auto *hall = controller ? controller->childFromPath("hall", gIODTPlane) : nullptr;
    if (!hall) return false;
    const char model[] = "MH248";
    const uint32_t far = 0;
    bool match = T70::property(hall, "model", model, sizeof(model)) &&
                 T70::property(hall, "hall_far_gpvalue", &far, sizeof(far));
    hall->release();
    auto *record = T70::mapHandoff();
    if (!record) return false;
    bool ready = T70::readReg(record, 0xf0) == 1 && T70::readReg(record, 0xf4) == 0 &&
                 T70::readReg(record, 0xf8) == 0 && T70::readReg(record, 0xfc) == 1;
    record->release();
    bool level;
    if (!match || !ready || !sample(level) || !IOService::start(provider)) return false;
    loop = IOWorkLoop::workLoop();
    timer = IOTimerEventSource::timerEventSource(this, poll);
    if (!loop || !timer || loop->addEventSource(timer) != kIOReturnSuccess) {
      OSSafeReleaseNULL(timer);
      IOService::stop(provider);
      return false;
    }
    setName("MH248");
    publishLevel(level);
    if (timer->setTimeoutMS(20) != kIOReturnSuccess) {
      stop(provider);
      return false;
    }
    registerService();
    return true;
  }

  void stop(IOService *provider) override
  {
    if (timer) {
      timer->disable();
      loop->removeEventSource(timer);
      OSSafeReleaseNULL(timer);
    }
    IOService::stop(provider);
  }

  void free() override
  {
    OSSafeReleaseNULL(loop);
    IOService::free();
  }
};
OSDefineMetaClassAndStructors(MH248, IOService)
