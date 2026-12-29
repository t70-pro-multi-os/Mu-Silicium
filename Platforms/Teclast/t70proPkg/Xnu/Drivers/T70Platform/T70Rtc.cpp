// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "T70Platform.h"
#include "T70Calendar.h"
#include <IOKit/IOLib.h>
#include <IOKit/rtc/IORTCController.h>

namespace {
bool rtcHandoff()
{
  // MtkUfsPrm publishes T7RT after validating the stock RTC and runtime PWRAP.
  auto *page = T70::mapHandoff();
  if (!page) return false;
  bool ready = T70::readReg(page, 0x880) == 0x54523754 && T70::readReg(page, 0x884) == 32 &&
               T70::readReg(page, 0x898) == 1 && T70::readReg(page, 0x89c) == 0;
  page->release();
  return ready;
}
}

class T70Rtc : public IORTC {
  OSDeclareDefaultStructors(T70Rtc)
  IOMemoryMap *pwrap = nullptr;
  IOLock *gate = nullptr;

  bool waitForState(unsigned state) const
  {
    for (unsigned i = 0; i < 1000; ++i) {
      uint32_t value = T70::readReg(pwrap, 0x8a8);
      if (value == UINT32_MAX || !(value & (1u << 15))) return false;
      if (((value >> 1) & 7) == state) return true;
      IODelay(10);
    }
    return false;
  }

  void command(unsigned offset, uint32_t value) const
  {
    *reinterpret_cast<volatile uint32_t *>(pwrap->getVirtualAddress() + offset) = value;
    __asm__ volatile("dsb oshst" ::: "memory");
  }

  bool readPmic(uint16_t address, uint16_t &value) const
  {
    // MT6789 SWINF2: the even address alone issues a read. Only clear a
    // response produced by this request, and wait for the channel to retire it.
    if ((address & 1) || !waitForState(0)) return false;
    command(0x880, address);
    if (!waitForState(6)) return false;
    uint32_t data = T70::readReg(pwrap, 0x894);
    command(0x8a4, 1);
    if (!waitForState(0) || data == UINT32_MAX) return false;
    value = static_cast<uint16_t>(data);
    return true;
  }

public:
  bool start(IOService *provider) override
  {
    if (!T70::isBoard() || !rtcHandoff()) return false;
    auto *rtc = provider->childFromPath("mt6366/mt6358rtc", gIODTPlane);
    if (!rtc) return false;
    const char chip[] = "mediatek,mt6358-rtc";
    bool match = T70::property(rtc, "compatible", chip, sizeof(chip));
    rtc->release();
    if (!match || !IORTC::start(provider)) return false;
    pwrap = T70::mapRange(provider, 0, 0x10026000, 4096, 0);
    gate = IOLockAlloc();
    uint16_t id;
    if (!pwrap || !gate || !readPmic(0x000a, id) || (id >> 8) != 0x66 || !getGMTTimeOfDay()) {
      IORTC::stop(provider);
      return false;
    }
    setName("MT6366 RTC");
    IOLog("MT6366 RTC: UTC calendar ready\n");
    registerService();
    publishResource("IORTC", this);
    return true;
  }

  long getGMTTimeOfDay() override
  {
    if (!gate || !pwrap || isInactive()) return 0;
    IOLockLock(gate);
    uint64_t seconds = t70ReadCalendar([this](uint16_t reg, uint16_t &value) {
      return readPmic(reg, value);
    });
    IOLockUnlock(gate);
    return static_cast<long>(seconds);
  }

  // The RTC and alarm are read-only during external boot.
  void setGMTTimeOfDay(long) override {}
  void setAlarmEnable(IOOptionBits) override {}

  void stop(IOService *provider) override
  {
    auto *resources = IOService::getResourceService();
    if (resources->getProperty("IORTC") == this) resources->removeProperty("IORTC");
    IORTC::stop(provider);
  }

  void free() override
  {
    if (gate) IOLockFree(gate);
    OSSafeReleaseNULL(pwrap);
    IORTC::free();
  }
};
OSDefineMetaClassAndStructors(T70Rtc, IORTC)
