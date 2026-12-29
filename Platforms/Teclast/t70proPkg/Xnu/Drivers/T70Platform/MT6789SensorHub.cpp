// SPDX-License-Identifier: BSD-2-Clause-Patent
// MT6789 tinysys sensor transport. ScpBootDxe owns power and reset. The AP
// consumes the sensor firmware's list, never probes the hub's private buses.
#include "MT6789SensorIO.h"
#include "MT6789Sensors.h"
#include "T70Calendar.h"
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSDictionary.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <kern/clock.h>
#include <libkern/c++/OSSymbol.h>

using MT6789::writeReg;
using T70::readReg;

namespace {
constexpr unsigned ackBit = 1u << MTK_HUB_PIN_ACK;
constexpr unsigned notifyBit = 1u << MTK_HUB_PIN_NOTIFY_IN;
constexpr uint32_t offsets[] = {0, 0, MTK_SCP_AUX_LIST, MTK_SCP_AUX_DEBUG,
                                MTK_SCP_AUX_CUSTOM_W, MTK_SCP_AUX_CUSTOM_R};
constexpr uint32_t sizes[] = {MTK_SCP_DATA_BYTES, 0x10000, 4096, 8192, 256, 256};

void readBytes(IOMemoryMap *map, uint32_t at, uint8_t *out, uint32_t count)
{
  for (unsigned i = 0; i < count; i += 4) {
    uint32_t word = readReg(map, at + i);
    memcpy(out + i, &word, 4);
  }
}

void writeBytes(IOMemoryMap *map, uint32_t at, const uint8_t *in, uint32_t count)
{
  for (unsigned i = 0; i < count; i += 4) {
    uint32_t word;
    memcpy(&word, in + i, 4);
    writeReg(map, at + i, word);
  }
}

bool bootRecord(MTK_SCP_HANDOFF &record)
{
  auto *page = T70::mapHandoff();
  if (!page) return false;
  constexpr unsigned offset = MTK_SCP_HANDOFF_ADDRESS & 0xfff;
  readBytes(page, offset, reinterpret_cast<uint8_t *>(&record), sizeof(record));
  bool stable = record.Signature == readReg(page, offset);
  page->release();
  return stable && mt6789SensorWindows(record, gDramBase, gDramSize);
}

bool printable(const char *value)
{
  if (!*value) return false;
  for (; *value; ++value) {
    if (*value < 32 || *value > 126 || *value == '/' || *value == '@') return false;
  }
  return true;
}

uint64_t uptimeNs()
{
  uint64_t ticks, ns;
  clock_get_uptime(&ticks);
  absolutetime_to_nanoseconds(ticks, &ns);
  return ns;
}
}

class MT6789SensorHub : public IOService {
  OSDeclareDefaultStructors(MT6789SensorHub)
  IOMemoryMap *infra = nullptr, *config = nullptr, *mailbox = nullptr;
  IOMemoryMap *tx = nullptr, *rx = nullptr, *data = nullptr, *aux = nullptr;
  IOWorkLoop *loop = nullptr;
  IOTimerEventSource *timer = nullptr;
  IOLock *gate = nullptr;
  MTK_SCP_HANDOFF record = {};
  MTK_HUB_LINK link = {};
  MTK_HUB_RING rings[MtkHubPayloadCount] = {};
  MTK_HUB_LIST catalog = {};
  IOService *devices[MTK_HUB_TYPE_LIMIT] = {};
  uint64_t enabled[MTK_HUB_TYPE_LIMIT] = {};
  int64_t lastTimestamp[MTK_HUB_TYPE_LIMIT] = {};
  uint8_t listBytes[4096] = {};
  bool online = false, restart = false;
  uint64_t syncAt = 0;

  bool awake(bool acquire)
  {
    uint32_t bit = acquire ? 1 : 2;
    writeReg(infra, 0xb14, 0xa0 | bit);
    uint32_t status = 0;
    for (unsigned i = 0; i < 1000; ++i) {
      status = readReg(infra, 0xb14) & (0xa0 | bit);
      if (status != (0xa0 | bit)) break;
      IODelay(10);
    }
    writeReg(infra, 0xb18, 0xa0 | bit);
    return status == 0xa0;
  }

  void acknowledge(uint32_t bit)
  {
    writeReg(config, MTK_HUB_CFG_SPM_CLEAR, 1);
    writeReg(rx, 0, bit);
  }

  // Poll only pins 13 and 14. Other mailbox clients own their own flags.
  bool notify(MTK_HUB_NOTIFY &event)
  {
    uint8_t bytes[MTK_HUB_NOTIFY_BYTES];
    readBytes(mailbox, MTK_HUB_PIN_NOTIFY_IN * 8, bytes, sizeof(bytes));
    acknowledge(notifyBit);
    return MtkHubParseNotify(bytes, &event) == MtkHubOk;
  }

  bool request(unsigned pin, const uint8_t *frame, size_t bytes, MTK_HUB_NOTIFY *reply)
  {
    if (!bytes || restart || !awake(true)) return false;
    const uint32_t bit = 1u << pin;
    bool accepted = false;
    uint32_t pending = readReg(rx, 0);
    if (pending != UINT32_MAX && !(readReg(tx, 0) & bit)) {
      if (pending & ackBit) acknowledge(ackBit);
      if (pending & notifyBit) consumeNotification();
      if (!restart) {
        writeBytes(mailbox, pin * 8, frame, bytes);
        writeReg(tx, 0, bit);
        for (unsigned poll = 0; poll < 1000; ++poll) {
          pending = readReg(rx, 0);
          if (pending == UINT32_MAX) break;
          if (pending & notifyBit) {
            MTK_HUB_NOTIFY event;
            if (!notify(event)) {
              if (reply) {
                IOLog("MT6789 SCP: malformed notify during request %u\n", frame[2]);
                break;
              }
            } else {
              if (reply && event.Command == frame[2]) {
                *reply = event;
                accepted = true;
                break;
              }
              handle(event);
              if (restart) break;
            }
          }
          if (!reply && (pending & ackBit)) {
            uint8_t ack[MTK_HUB_ACK_BYTES];
            int result;
            readBytes(mailbox, MTK_HUB_PIN_ACK * 8, ack, sizeof(ack));
            acknowledge(ackBit);
            MTK_HUB_STATUS status = MtkHubAcceptAck(&link, ack, &result);
            if (status == MtkHubOk || status == MtkHubRefused) {
              accepted = status == MtkHubOk;
              break;
            }
          }
          if (poll % 10 == 9) IOSleep(1);
          else IODelay(10);
        }
      }
    }
    bool released = awake(false);
    if (!released) restart = true;
    return accepted && released;
  }

  bool control(uint8_t type, uint8_t command, const uint8_t *payload, uint8_t length)
  {
    uint8_t frame[MTK_HUB_CONTROL_MAX];
    size_t bytes = MtkHubBuildControl(&link, type, command, payload, length, frame);
    bool ok = request(MTK_HUB_PIN_CONTROL, frame, bytes, nullptr);
    MtkHubCancelPending(&link);
    return ok;
  }

  bool query(uint8_t command, MTK_HUB_NOTIFY &reply)
  {
    uint8_t frame[MTK_HUB_NOTIFY_BYTES];
    size_t size = MtkHubBuildNotify(&link, 0, command, nullptr, frame);
    return request(MTK_HUB_PIN_NOTIFY_OUT, frame, size, &reply);
  }

  bool share()
  {
    MTK_HUB_SHARE_ENTRY entries[MtkHubPayloadCount];
    for (unsigned i = 0; i < MtkHubPayloadCount; ++i) {
      uint8_t header[MTK_HUB_RING_HEADER];
      uint32_t stride = MtkHubPayloadItemBytes(static_cast<MTK_HUB_PAYLOAD>(i));
      if (!MtkHubRingInit(&rings[i], sizes[i], stride, header)) return false;
      writeBytes(i ? aux : data, offsets[i], header, sizeof(header));
      entries[i] = {static_cast<uint8_t>(i), (i ? record.AuxBase : record.DataBase) + offsets[i]};
    }
    uint8_t payload[36];
    uint8_t bytes = MtkHubSharePayload(payload, entries, 4);
    if (!bytes || !control(0, MtkHubShareMemory, payload, bytes)) return false;
    bytes = MtkHubSharePayload(payload, entries + 4, 2);
    return bytes && control(0, MtkHubShareMemory, payload, bytes);
  }

  void sync()
  {
    MTK_HUB_TIME_SYNC time = {};
    time.BootNs = time.SchedulerNs = uptimeNs();
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(time.Counter));
    clock_sec_t seconds;
    clock_usec_t micros;
    clock_get_calendar_microtime(&seconds, &micros);
    time.Microsecond = micros;
    time.Second = seconds % 60;
    time.Minute = seconds / 60 % 60;
    time.Hour = seconds / 3600 % 24;
    // Split the UTC day count with the same calendar rules as the RTC.
    uint64_t days = seconds / 86400;
    unsigned year = 1970;
    while (year <= 2095 && days >= 365u + t70Leap(year)) {
      days -= 365 + t70Leap(year);
      ++year;
    }
    if (year > 2095) return;
    unsigned lengths[] = {31, t70Leap(year) ? 29u : 28u, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    while (days >= lengths[time.Month]) days -= lengths[time.Month++];
    time.Month++;
    time.Day = days + 1;
    uint8_t payload[MTK_HUB_TIME_SYNC_BYTES];
    uint8_t length = MtkHubTimeSyncPayload(payload, &time);
    syncAt = time.BootNs + 10000000000ULL;
    if (!control(0, MtkHubTimeSync, payload, length)) IOLog("MT6789 SCP: time sync unavailable\n");
  }

  bool discover()
  {
    auto &list = rings[MtkHubPayloadList];
    for (unsigned attempt = 0; attempt < 4 && !restart; ++attempt) {
      MTK_HUB_NOTIFY reply;
      list.Read = 0;
      writeReg(aux, MTK_SCP_AUX_LIST, 0);
      if (!query(MtkHubNotifyList, reply)) continue;
      uint32_t offset, bytes;
      if (MtkHubRingSpan(&list, MtkHubNotifyWritePosition(&reply), &offset, &bytes) != MtkHubOk ||
          offset != 0 || bytes > sizeof(listBytes)) continue;
      uint8_t header[MTK_HUB_RING_HEADER];
      readBytes(aux, MTK_SCP_AUX_LIST, header, sizeof(header));
      if (!MtkHubRingHeaderMatches(&list, header)) return false;
      readBytes(aux, MTK_SCP_AUX_LIST + sizeof(header), listBytes, bytes);
      MtkHubRingAdvance(&list, bytes);
      writeReg(aux, MTK_SCP_AUX_LIST, list.Read);
      if (MtkHubListParse(&catalog, listBytes, bytes) == MtkHubOk) return true;
    }
    return false;
  }

  void publishSensor(uint8_t type)
  {
    if (!MtkHubListHas(&catalog, type) || devices[type]) return;
    const char *model = catalog.Name[type];
    const char *kind = mt6789SensorKind(type);
    char name[80];
    snprintf(name, sizeof(name), "%s %s %u", printable(model) ? model : "MT6789 SCP", kind, type);
    IOService *device = new IOService;
    if (!device) return;
    if (!device->init() || !device->setProperty("SensorType", type, 32) ||
        !device->setProperty("SensorKind", kind) ||
        !device->setProperty("Gain", catalog.Gain[type], 32) || !device->attach(this)) {
      device->release();
      return;
    }
    device->setName(name);
    if (printable(model)) device->setProperty("Model", model);
    if (printable(catalog.Vendor[type])) device->setProperty("Vendor", catalog.Vendor[type]);
    devices[type] = device;
    device->registerService();
    IOLog("MT6789 SCP: sensor %u %s (%s)\n", type, kind, printable(model) ? model : "unnamed");
  }

  bool setPeriod(uint8_t type, uint64_t period)
  {
    if (!devices[type] || !MtkHubListHas(&catalog, type)) return false;
    if (period == enabled[type]) return true;
    uint8_t payload[16];
    uint8_t bytes = period ? MtkHubEnablePayload(payload, period, 0) : 0;
    if (period && !bytes) return false;
    if (!control(type, period ? MtkHubEnable : MtkHubDisable, payload, bytes)) return false;
    enabled[type] = period;
    if (!period) devices[type]->removeProperty("LatestSample");
    devices[type]->setProperty("SamplePeriodNs", period, 64);
    return true;
  }

  void deliver(const MTK_HUB_ITEM &item)
  {
    unsigned type = item.Type;
    if (!enabled[type] || item.Action != MtkHubActionData ||
        item.Timestamp <= lastTimestamp[type] || !devices[type]) return;
    int64_t values[6];
    for (unsigned i = 0; i < 6; ++i)
      values[i] = mt6789MicroUnits(item.Value[i], catalog.Gain[type]);
    auto *sensor = devices[type];
    OSDictionary *report = OSDictionary::withCapacity(3);
    if (!report) return;
    OSData *samples = OSData::withBytes(values, sizeof(values));
    OSNumber *stamp = OSNumber::withNumber(static_cast<uint64_t>(item.Timestamp), 64);
    OSNumber *accuracy = OSNumber::withNumber(item.Accuracy, 8);
    if (samples && stamp && accuracy && report->setObject("ValuesMicroUnits", samples) &&
        report->setObject("SCPTimestampNs", stamp) && report->setObject("Accuracy", accuracy) &&
        sensor->setProperty("LatestSample", report)) {
      if (!lastTimestamp[type])
        IOLog("MT6789 SCP: first sample %u = %lld,%lld,%lld micro-units\n",
              type, values[0], values[1], values[2]);
      lastTimestamp[type] = item.Timestamp;
    }
    OSSafeReleaseNULL(samples);
    OSSafeReleaseNULL(stamp);
    OSSafeReleaseNULL(accuracy);
    report->release();
  }

  void handle(const MTK_HUB_NOTIFY &event)
  {
    if (event.Command == MtkHubNotifyReady) {
      restart = true;
      return;
    }
    if (!online || event.Command > MtkHubNotifySuperFull) return;
    unsigned id = event.Command >= MtkHubNotifySuperData ? MtkHubPayloadSuper : MtkHubPayloadData;
    auto *region = id ? aux : data;
    auto &ring = rings[id];
    uint8_t header[MTK_HUB_RING_HEADER];
    readBytes(region, 0, header, sizeof(header));
    if (!MtkHubRingHeaderMatches(&ring, header)) {
      restart = true;
      return;
    }
    uint32_t write = MtkHubNotifyWritePosition(&event);
    for (unsigned span = 0; span < 2; ++span) {
      uint32_t at, bytes;
      if (MtkHubRingSpan(&ring, write, &at, &bytes) != MtkHubOk) return;
      // Preserve the newest records if a slow client missed a full burst.
      if (bytes / ring.ItemBytes > 256) at += bytes - 256 * ring.ItemBytes;
      for (uint32_t end = ring.Read + bytes; at < end; at += ring.ItemBytes) {
        uint8_t payload[MTK_HUB_ITEM_BYTES];
        MTK_HUB_ITEM item;
        readBytes(region, sizeof(header) + at, payload, sizeof(payload));
        if (MtkHubDecodeItem(payload, &item) == MtkHubOk) deliver(item);
      }
      MtkHubRingAdvance(&ring, bytes);
      writeReg(region, 0, ring.Read);
    }
  }

  void consumeNotification()
  {
    MTK_HUB_NOTIFY event;
    if (notify(event)) handle(event);
  }

  static void poll(OSObject *owner, IOTimerEventSource *source)
  {
    auto *self = OSDynamicCast(MT6789SensorHub, owner);
    if (!self || self->isInactive()) return;
    IOLockLock(self->gate);
    if (self->online) {
      uint32_t pending = readReg(self->rx, 0);
      if (pending == UINT32_MAX) self->restart = true;
      else if (pending & notifyBit) self->consumeNotification();
      if (!self->restart && uptimeNs() >= self->syncAt) self->sync();
      if (self->restart) {
        self->online = false;
        self->setProperty("Online", false);
        IOLog("MT6789 SCP: session ended, stale samples invalidated\n");
        for (auto *sensor : self->devices)
          if (sensor) sensor->removeProperty("LatestSample");
      } else source->setTimeoutMS(10);
    }
    IOLockUnlock(self->gate);
  }

  bool connect(IOService *provider)
  {
    infra = MT6789::mapInfra(provider, 0);
    config = T70::mapRange(provider, 1, 0x10724000, 4096, 0);
    mailbox = T70::mapRange(provider, 16, 0x107fd000, 256, 0);
    tx = T70::mapRange(provider, 17, 0x107fd100, 4, 0);
    rx = T70::mapRange(provider, 18, 0x107fd10c, 4, 0);
    data = MT6789::mapWindow(record.DataBase, record.DataBytes, 0);
    aux = MT6789::mapWindow(record.AuxBase, record.AuxBytes, 0);
    gate = IOLockAlloc();
    if (!infra || !config || !mailbox || !tx || !rx || !data || !aux || !gate) return false;
    MTK_SCP_HANDOFF proof = {};
    if (!bootRecord(proof) || memcmp(&proof, &record, sizeof(record))) return false;
    MTK_HUB_NOTIFY reply;
    if (!(record.Flags & MTK_SCP_FLAG_SENSOR_READY) && !query(MtkHubNotifyReady, reply)) return false;
    if (!share()) return false;
    sync();
    if (!discover()) return false;
    loop = IOWorkLoop::workLoop();
    timer = IOTimerEventSource::timerEventSource(this, poll);
    if (!loop || !timer || loop->addEventSource(timer) != kIOReturnSuccess) {
      OSSafeReleaseNULL(timer);
      return false;
    }
    return true;
  }

public:
  bool start(IOService *provider) override
  {
    if (!T70::isBoard() || !bootRecord(record)) {
      IOLog("MT6789 SCP: no valid firmware handoff (step %u, status %d)\n", record.Step, record.Status);
      return false;
    }
    if (!IOService::start(provider)) return false;
    if (!connect(provider)) {
      IOLog("MT6789 SCP: sensor session unavailable, no devices published\n");
      IOService::stop(provider);
      return false;
    }
    setName("MT6789 SCP Sensor Hub");
    for (uint8_t type = 1; type < MTK_HUB_TYPE_LIMIT; ++type) publishSensor(type);
    setProperty("CatalogCount", catalog.Count, 32);
    IOLog("MT6789 SCP: %u sensor types, light %u, proximity %u\n", catalog.Count,
          MtkHubListHas(&catalog, MtkHubLight), MtkHubListHas(&catalog, MtkHubProximity));
    IOLockLock(gate);
    online = true;
    const uint8_t initial[] = {MtkHubAccelerometer, MtkHubGyroscope, MtkHubMagnetometer,
                               MtkHubDeviceOrientation, MtkHubLight, MtkHubProximity,
                               MtkHubGravity, MtkHubRotationVector, MtkHubStepCounter};
    for (uint8_t type : initial) {
      if (devices[type] && !setPeriod(type, 100000000))
        IOLog("MT6789 SCP: type %u enable not acknowledged\n", type);
    }
    bool started = !restart && timer->setTimeoutMS(10) == kIOReturnSuccess;
    if (!started) online = false;
    IOLockUnlock(gate);
    if (!started) {
      stop(provider);
      return false;
    }
    setProperty("Online", true);
    registerService();
    return true;
  }

  using IOService::callPlatformFunction;
  IOReturn callPlatformFunction(const OSSymbol *function, bool wait, void *p1, void *p2,
                               void *p3, void *p4) override
  {
    if (!function || !function->isEqualTo("MT6789SetSensorPeriodNs"))
      return IOService::callPlatformFunction(function, wait, p1, p2, p3, p4);
    if (!p1 || !p2) return kIOReturnBadArgument;
    uint32_t type = *static_cast<uint32_t *>(p1);
    uint64_t period = *static_cast<uint64_t *>(p2);
    if (!type || type >= MTK_HUB_TYPE_LIMIT || (period && period < 1000000) || period > INT64_MAX)
      return kIOReturnBadArgument;
    if (!gate || isInactive()) return kIOReturnOffline;
    IOLockLock(gate);
    bool ok = online && setPeriod(type, period);
    IOLockUnlock(gate);
    return ok ? kIOReturnSuccess : kIOReturnNotReady;
  }

  void stop(IOService *provider) override
  {
    if (timer) {
      timer->disable();
      loop->removeEventSource(timer);
      OSSafeReleaseNULL(timer);
    }
    IOLockLock(gate);
    online = false;
    for (unsigned i = 1; i < MTK_HUB_TYPE_LIMIT; ++i) {
      if (enabled[i] && !restart) setPeriod(i, 0);
    }
    IOLockUnlock(gate);
    for (auto *&device : devices) {
      if (!device) continue;
      device->terminate();
      OSSafeReleaseNULL(device);
    }
    IOService::stop(provider);
  }

  void free() override
  {
    if (gate) IOLockFree(gate);
    OSSafeReleaseNULL(loop);
    OSSafeReleaseNULL(aux);
    OSSafeReleaseNULL(data);
    OSSafeReleaseNULL(tx);
    OSSafeReleaseNULL(rx);
    OSSafeReleaseNULL(mailbox);
    OSSafeReleaseNULL(config);
    OSSafeReleaseNULL(infra);
    IOService::free();
  }
};
OSDefineMetaClassAndStructors(MT6789SensorHub, IOService)
