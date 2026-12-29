// SPDX-License-Identifier: BSD-2-Clause-Patent
// I2C0 and I2C6 have independent firmware handoffs and clock sources.
#include "T70Platform.h"
#include "T70HimaxDevice.hpp"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/task.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
extern "C" {
#include <Library/HimaxCore.h>
#include <Library/StockPowerCore.h>
}

namespace {
constexpr uint64_t busBase = 0x1101a000;
constexpr uint64_t dmaBase = 0x10217480;
constexpr uint64_t touchBase = 0x11e00000;
constexpr uint64_t touchDma = 0x10217080;
constexpr uint32_t busHz = 400000;

struct Registers {
  IOMemoryMap *bus;
  IOMemoryMap *dma;
};

MI_U32 readRegister(void *context, unsigned region, unsigned offset, unsigned width)
{
  auto *maps = static_cast<Registers *>(context);
  auto *map = region ? maps->dma : maps->bus;
  if (width == 4) return T70::readReg(map, offset);
  auto address = map->getVirtualAddress() + offset;
  MI_U32 value = width == 1 ? *reinterpret_cast<volatile uint8_t *>(address)
                            : *reinterpret_cast<volatile uint16_t *>(address);
  __asm__ volatile("dmb oshld" ::: "memory");
  return value;
}

void writeRegister(void *context, unsigned region, unsigned offset, unsigned width, MI_U32 value)
{
  auto *maps = static_cast<Registers *>(context);
  auto address = (region ? maps->dma : maps->bus)->getVirtualAddress() + offset;
  if (width == 1) *reinterpret_cast<volatile uint8_t *>(address) = value;
  else if (width == 2) *reinterpret_cast<volatile uint16_t *>(address) = value;
  else *reinterpret_cast<volatile uint32_t *>(address) = value;
  __asm__ volatile("dsb oshst" ::: "memory");
}

MI_U64 nowUs(void *)
{
  uint64_t ticks, ns;
  clock_get_uptime(&ticks);
  absolutetime_to_nanoseconds(ticks, &ns);
  return ns / 1000;
}

void delayUs(void *, unsigned us) { IODelay(us); }
void fence(void *) { __asm__ volatile("dsb osh" ::: "memory"); }

bool clientMatches(IOService *bus, const char *name, const char *compatible, uint32_t address)
{
  auto *child = bus->childFromPath(name, gIODTPlane);
  if (!child) return false;
  const bool match = T70::property(child, "reg", &address, sizeof(address)) &&
                     T70::property(child, "compatible", compatible, strlen(compatible) + 1);
  child->release();
  return match;
}

uint32_t sourceClock(bool touch, T70Handoff &panel)
{
  auto *map = T70::mapHandoff();
  if (!map) return 0;
  const uint32_t ready = T70::readReg(map, 0x80);
  const uint32_t offset = touch ? 0x84 : 0x88;
  const uint32_t hz = T70::readReg(map, offset);
  if (touch) {
    panel = {T70::readReg(map, 0xa0), T70::readReg(map, 0xa4),
             T70::readReg(map, 0xa8), T70::readReg(map, 0xac)};
  }
  const bool valid = (ready & (touch ? 1u : 2u)) && T70::readReg(map, 0x8c) == 1 &&
                     T70::readReg(map, 0x80) == ready && T70::readReg(map, offset) == hz &&
                     (!touch || (panel.ready == 1 && panel.address == T70_ADDR && panel.irq == T70_IRQ &&
                                 panel.version == 1 && T70::readReg(map, 0xa0) == 1));
  map->release();
  return valid && hz >= 1000000 && hz <= 1000000000 ? hz : 0;
}

template<unsigned address>
SP_POWER_STATUS readChip(void *context, SP_U8 reg, SP_U8 length, SP_U8 *data)
{
  auto *bus = static_cast<MI_CONTROLLER *>(context);
  if (!length || length > 16 || !data) return SpPowerInvalid;
  MI_STATUS result = MiTransferTimed(bus, address, &reg, 1, 0, data, length, 0, 10000);
  return result == MiOk ? SpPowerOk : SpPowerIoError;
}
}

class T70I2c : public IOService {
  OSDeclareDefaultStructors(T70I2c)
  Registers maps = {};
  MI_CONTROLLER bus = {};
  IOLock *gate = nullptr;
  bool online = false;
  bool typeC = false;
  bool charger = false;
  bool touch = false;
  T70Panel panel = {};
  IOService *gpio = nullptr;
  IOService *digitizer = nullptr;
  IOBufferMemoryDescriptor *buffer = nullptr;
  bool prepared = false;

  static int ownsPanel(void *context)
  {
    auto *self = static_cast<T70I2c *>(context);
    return self->touch && self->gpio && !self->isInactive() && !self->gpio->isInactive() &&
           self->bus.Ready && self->bus.DmaSafe;
  }

  static int interruptPending(void *context)
  {
    auto *self = static_cast<T70I2c *>(context);
    uint32_t pin = T70_IRQ;
    bool high;
    IOReturn status = self->gpio->callPlatformFunction("T70ReadGPIOInput", false,
                                                        &pin, &high, nullptr, nullptr);
    return status == kIOReturnSuccess ? static_cast<int>(!high) : -1;
  }

  bool startTouch()
  {
    auto *match = IOService::serviceMatching("T70Gpio");
    if (!match) return false;
    gpio = IOService::waitForMatchingService(match, 500000000);
    match->release();
    if (!gpio || interruptPending(this) < 0) return false;

    // I2C0 has no IOMMU in the verified stock tree. A single uncached page
    // supplies distinct, cache-line-aligned TX and RX windows for APDMA.
    const IOOptionBits flags = static_cast<IOOptionBits>(kIODirectionInOut) |
        static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
        static_cast<IOOptionBits>(kIOMemoryMapperNone) | static_cast<IOOptionBits>(kIOMapInhibitCache);
    buffer = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, flags, 4096, 0xffffff000ULL);
    if (!buffer || buffer->prepare(kIODirectionInOut) != kIOReturnSuccess) return false;
    prepared = true;
    IOByteCount length = 0;
    panel.dmaAddress = buffer->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
    if (length < T70_DMA_SIZE) return false;
    panel.coherent = static_cast<volatile uint8_t *>(buffer->getBytesNoCopy());
    panel.capacity = T70_DMA_SIZE;
    panel.controller = &bus;
    panel.owner = this;
    panel.ownsPanel = ownsPanel;
    panel.irqPending = interruptPending;
    panel.length = HM_EVENT_BYTES;
    PE_Video video = {};
    if (PE_current_console(&video) != 0) return false;
    if (video.v_width == 2240 && video.v_height == 1400) panel.clockwise = 270;
    else if (video.v_width == 1400 && video.v_height == 2240) panel.clockwise = 0;
    else return false;
    digitizer = T70StartDigitizer(this, &panel);
    IOLog("MT6789 I2C0: Himax HX83132 at 0x48, IOHID start %u\n", digitizer != nullptr);
    return digitizer != nullptr;
  }

  bool attachBus(IOService *provider)
  {
    uint32_t hz = sourceClock(touch, panel.handoff);
    if (!hz) {
      IOLog("MT6789 I2C%u: no firmware release or source clock\n", touch ? 0 : 6);
      return false;
    }
    maps.bus = T70::mapRange(provider, 0, touch ? touchBase : busBase, 4096, 0);
    maps.dma = T70::mapRange(provider, 1, touch ? touchDma : dmaBase, 128, 0);
    gate = IOLockAlloc();
    if (!maps.bus || !maps.dma || !gate) return false;
    for (unsigned i = 0; i < 2; ++i) {
      if ((T70::readReg(maps.bus, 0x24) & 1) || (T70::readReg(maps.dma, 8) & 1)) return false;
      IODelay(10);
    }
    const MI_IO io = {&maps, readRegister, writeRegister, nowUs, delayUs, fence, nullptr, nullptr};
    if (MiInitialize(&bus, &io, hz, busHz) != MiOk) return false;
    if (touch) return startTouch();

    SP_HUSB311_IDENTITY tcpc = {};
    SP_SC8989X_IDENTITY sc = {};
    typeC = clientMatches(provider, "husb311", "hynetek,husb311", 0x4e) &&
            SpReadHusb311Identity(readChip<0x4e>, &bus, &tcpc) == SpPowerOk && tcpc.StockDriverRecognizesId;
    charger = clientMatches(provider, "sc8989x", "southchip,sc89890h", 0x6a) &&
              SpReadSc8989xIdentity(readChip<0x6a>, &bus, &sc) == SpPowerOk &&
              sc.StockDriverRecognizesCode && (sc.PartCode == 2 || sc.PartCode == 4);
    IOLog("MT6789 I2C6: %u Hz, HUSB311 %04x:%04x, SC89890H part %u\n",
          bus.Timing.ActualHz, tcpc.VendorId, tcpc.DeviceId, sc.PartCode);
    if ((!typeC && !charger) || !bus.Ready || !bus.DmaSafe) return false;
    return setProperty("ActualFrequency", bus.Timing.ActualHz, 32) &&
           setProperty("HUSB311Detected", typeC) && setProperty("SC89890HDetected", charger);
  }

public:
  IOService *probe(IOService *provider, SInt32 *score) override
  {
    if (!T70::isBoard() ||
        !T70::property(provider, "clock-frequency", &busHz, sizeof(busHz))) return nullptr;
    touch = T70::hasRange(provider, 0, touchBase, 4096) &&
            T70::hasRange(provider, 1, touchDma, 128) &&
            clientMatches(provider, "himax", "himax,hxcommon", T70_ADDR);
    if (!touch && !(T70::hasRange(provider, 0, busBase, 4096) &&
                    T70::hasRange(provider, 1, dmaBase, 128))) return nullptr;
    return IOService::probe(provider, score);
  }

  bool start(IOService *provider) override
  {
    if (!IOService::start(provider)) return false;
    setName(touch ? "MT6789 I2C0" : "MT6789 I2C6");
    if (!attachBus(provider)) {
      IOService::stop(provider);
      return false;
    }
    online = true;
    registerService();
    return true;
  }

  // These queries run on a sleepable thread. The controller and bus recovery
  // are serialized for the entire multi-register snapshot.
  using IOService::callPlatformFunction;
  IOReturn callPlatformFunction(const OSSymbol *function, bool wait, void *p1, void *p2,
                               void *p3, void *p4) override
  {
    const bool power = function && function->isEqualTo("T70ReadTypeCPower");
    const bool charge = function && function->isEqualTo("T70ReadChargeState");
    if (!power && !charge) return IOService::callPlatformFunction(function, wait, p1, p2, p3, p4);
    if (!p1 || !gate) return kIOReturnBadArgument;
    IOLockLock(gate);
    IOReturn status = kIOReturnOffline;
    if (online && !isInactive() && (power ? typeC : charger)) {
      SP_POWER_STATUS result = power ?
        SpReadHusb311PowerStatus(readChip<0x4e>, &bus, static_cast<SP_HUSB311_POWER_STATUS *>(p1)) :
        SpReadSc8989xChargeState(readChip<0x6a>, &bus, static_cast<SP_SC8989X_CHARGE_STATE *>(p1));
      if (!bus.Ready || !bus.DmaSafe) online = false;
      status = result == SpPowerOk ? kIOReturnSuccess : kIOReturnIOError;
    }
    IOLockUnlock(gate);
    return status;
  }

  void stop(IOService *provider) override
  {
    if (digitizer) {
      T70StopDigitizer(this, digitizer);
      digitizer = nullptr;
    }
    IOLockLock(gate);
    online = false;
    IOLockUnlock(gate);
    IOService::stop(provider);
  }

  void free() override
  {
    OSSafeReleaseNULL(gpio);
    if (prepared && !bus.DmaSafe && MiStop(&bus) != MiOk) {
      // Retain the DMA allocation if the engine can still access it.
      IOLog("HX83132: DMA stop unconfirmed, retaining DMA page\n");
      buffer = nullptr;
    }
    if (buffer && prepared) buffer->complete(kIODirectionInOut);
    OSSafeReleaseNULL(buffer);
    if (gate) IOLockFree(gate);
    OSSafeReleaseNULL(maps.bus);
    OSSafeReleaseNULL(maps.dma);
    IOService::free();
  }
};
OSDefineMetaClassAndStructors(T70I2c, IOService)
