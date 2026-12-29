// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "T70SdPio.h"
#include "MT6789Restore.h"
#include <libkern/crypto/sha2.h>
#include "T70UsbDisk.h"
#include "../T70Platform/T70Platform.h"
#include "../T70Ufs/T70UfsMemory.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOKitKeys.h>
#include <kern/clock.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <IOKit/IOBSD.h>
#include <sys/errno.h>
#include <sys/param.h>
#include <libkern/crc.h>
#include <pexpert/pexpert.h>

extern "C" { extern uint64_t gDramBase, gDramSize; }

namespace {
constexpr uint64_t handoffSize = 0x1000;
constexpr size_t readBufferBytes = T70_SD_MAX_READ_BLOCKS * T70_SD_BLOCK_BYTES;

struct DiskHandoff {
  uint32_t kind;
  uint32_t last;
  uint32_t probeLba;
  uint32_t probeCrc;
  uint32_t blockSize;
  uint32_t hubPort;
  uint32_t interfaceNumber;
};

bool readHandoff(IOService *provider, DiskHandoff &handoff)
{
  if (!PE_parse_boot_argn("t70-media", &handoff.kind, sizeof(handoff.kind)) ||
      !PE_parse_boot_argn("t70-last", &handoff.last, sizeof(handoff.last)) ||
      !PE_parse_boot_argn("t70-lba", &handoff.probeLba, sizeof(handoff.probeLba)) ||
      !PE_parse_boot_argn("t70-crc", &handoff.probeCrc, sizeof(handoff.probeCrc)) ||
      !PE_parse_boot_argn("t70-bs", &handoff.blockSize, sizeof(handoff.blockSize)) ||
      handoff.last == 0 || handoff.probeLba > handoff.last) {
    return false;
  }
  if (handoff.kind == T70_DISK_USB) {
    if (!PE_parse_boot_argn("t70-port", &handoff.hubPort, sizeof(handoff.hubPort)) ||
        !PE_parse_boot_argn("t70-if", &handoff.interfaceNumber, sizeof(handoff.interfaceNumber)) ||
        handoff.hubPort > T70_USB_HUB_MAX_PORTS || handoff.interfaceNumber > UINT8_MAX ||
        (handoff.blockSize != T70_SD_BLOCK_BYTES && handoff.blockSize != T70_DISK_MAX_BLOCK_BYTES)) {
      return false;
    }
  } else if (handoff.kind != T70_DISK_SD || handoff.blockSize != T70_SD_BLOCK_BYTES ||
             handoff.last <= T70_SD_MAX_BYTE_ADDRESSED_LBA) {
    return false;
  }

  if (!T70::isBoard()) return false;
  const bool usb = handoff.kind == T70_DISK_USB;
  if (provider == IOService::getResourceService()) {
    // Old media have no controller nubs. Never claim the same controller twice.
    auto *bus = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
    if (!bus) return false;
    const bool legacy = !bus->getProperty("t70-external-controllers");
    bus->release();
    return legacy;
  }

  const char usbName[] = "mediatek,mt6789-usb20";
  const char sdName[] = "mediatek,mt6789-mmc";
  const uint32_t slot = 1;
  if (usb) {
    return T70::property(provider, "compatible", usbName, sizeof(usbName)) &&
           T70::hasRange(provider, 0, T70_USB_MUSB_BASE, T70_USB_MUSB_SIZE) &&
           T70::hasRange(provider, 1, T70_USB_PHY_BASE, T70_USB_PHY_SIZE);
  }
  return T70::property(provider, "compatible", sdName, sizeof(sdName)) &&
         T70::property(provider, "host-index", &slot, sizeof(slot)) &&
         T70::hasRange(provider, 0, T70_SD_MSDC_BASE, T70_SD_MSDC_SIZE) &&
         T70::hasRange(provider, 1, 0x11ef0000, 4096);
}

IOMemoryMap *mapRegisters(uint64_t address, uint64_t size, IOOptionBits flags)
{
  auto *memory = IODeviceMemory::withRange(address, size);
  if (!memory) return nullptr;
  auto *mapping = memory->map(kIOMapInhibitCache | flags);
  memory->release();
  if (mapping && mapping->getLength() < size) {
    mapping->release();
    return nullptr;
  }
  return mapping;
}

template<typename T>
T readMmio(void *context, uint32_t offset)
{
  auto *map = static_cast<IOMemoryMap *>(context);
  const T value = *reinterpret_cast<volatile T *>(map->getVirtualAddress() + offset);
  __asm__ volatile("dmb oshld" ::: "memory");
  return value;
}

template<typename T>
void writeMmio(void *context, uint32_t offset, T value)
{
  auto *map = static_cast<IOMemoryMap *>(context);
  *reinterpret_cast<volatile T *>(map->getVirtualAddress() + offset) = value;
  __asm__ volatile("dsb oshst" ::: "memory");
}

template<typename T>
int musbRead(void *context, uint32_t offset, T *value)
{
  *value = readMmio<T>(context, offset);
  return 1;
}

template<typename T>
int musbWrite(void *context, uint32_t offset, T value)
{
  writeMmio<T>(context, offset, value);
  return 1;
}

uint64_t musbNow(void *)
{
  uint64_t ticks, nanoseconds;
  clock_get_uptime(&ticks);
  absolutetime_to_nanoseconds(ticks, &nanoseconds);
  return nanoseconds / 1000;
}

void delay(void *, uint32_t us)
{
  if (us >= 1000) IOSleep(us / 1000);
  IODelay(us % 1000);
}

int claimMusb(void *) { return 1; }
void leaveMusb(void *) {}

bool readFirmwareUsbRecord(MUSB_HOST_CONFIG &config, uint16_t &port, uint16_t &change)
{
  if (!T70UfsRangeOutsideOwnedRam(T70_USB_HANDOFF_PAGE, handoffSize, gDramBase, gDramSize)) {
    return false;
  }
  auto *record = mapRegisters(T70_USB_HANDOFF_PAGE, handoffSize, kIOMapReadOnly);
  if (!record) return false;

  const auto magic = readMmio<uint64_t>(record, 0);
  uint32_t words[T70_USB_HANDOFF_WORDS];
  for (unsigned index = 0; index < T70_USB_HANDOFF_WORDS; index++) {
    words[index] = readMmio<uint32_t>(record, T70_USB_HANDOFF_OFFSET + index * sizeof(uint32_t));
  }
  const auto ready = readMmio<uint32_t>(record, T70_USB_HANDOFF_OFFSET);
  record->release();
  return magic == T70_USB_HANDOFF_MAGIC && ready == words[0] &&
         T70UsbDecodeFirmwareRecord(words, &config, &port, &change);
}

IOReturn readSdResult(T70_SD_READ_STATUS status)
{
  switch (status) {
    case T70SdReadSuccess:     return kIOReturnSuccess;
    case T70SdReadBadArgument: return kIOReturnBadArgument;
    case T70SdReadNotReady:    return kIOReturnNotReady;
    case T70SdReadTimeout:     return kIOReturnTimeout;
    case T70SdReadError:       return kIOReturnIOError;
  }
  return kIOReturnIOError;
}

IOReturn readUsbResult(MUSB_STATUS status)
{
  switch (status) {
    case MusbOk:           return kIOReturnSuccess;
    case MusbInvalid:      return kIOReturnBadArgument;
    case MusbDisconnected: return kIOReturnNoMedia;
    case MusbNotReady:     return kIOReturnNotReady;
    case MusbTimeout:      return kIOReturnTimeout;
    default:               return kIOReturnIOError;
  }
}
}

class NativeT70ExternalBlock : public IOBlockStorageDevice {
  OSDeclareDefaultStructors(NativeT70ExternalBlock)

  IOMemoryMap *registers_ = nullptr;
  IOLock *gate_ = nullptr;
  uint8_t *buffer_ = nullptr;
  uint32_t lastBlock_ = 0;
  uint32_t blockSize_ = 0;
  uint32_t kind_ = 0;
  bool online_ = false;
  NativeT70ExternalBlock *host_ = nullptr;
  MT6789::RestoreWindow window_ = {};
  bool publishRestore();
  MUSB_HOST usbHost_ = {};
  T70_USB_DISK usbDisk_ = {};

  void releaseResources();
  bool attachDisk(const DiskHandoff &handoff);
  bool attachUsb(const DiskHandoff &handoff);
  IOReturn readChunk(uint32_t block, uint16_t count);

public:
  bool systemOS() {
    return host_ && window_.count == 6451200 && !strcmp(getName(), "SystemOS") &&
           __atomic_load_n(&host_->online_, __ATOMIC_ACQUIRE);
  }

  IOService *probe(IOService *, SInt32 *) override;
  bool start(IOService *) override;
  void stop(IOService *) override;
  void free() override;

  IOReturn doEjectMedia() override { return kIOReturnUnsupported; }
  IOReturn doFormatMedia(UInt64) override { return kIOReturnNotWritable; }
  UInt32 doGetFormatCapacities(UInt64 *, UInt32) const override { return 0; }
  char *getVendorString() override { return const_cast<char *>("MediaTek"); }
  char *getProductString() override {
    if (host_) return const_cast<char *>(getName());
    return const_cast<char *>(kind_ == T70_DISK_USB ? "MT6789 MUSB" : "MT6789 MSDC1");
  }
  char *getRevisionString() override { return const_cast<char *>("1"); }
  char *getAdditionalDeviceInfoString() override { return const_cast<char *>(kind_ == T70_DISK_USB ? "USB 2.0 Bulk-Only Transport" : "MSDC1 SDHC/SDXC PIO"); }

  IOReturn reportBlockSize(UInt64 *) override;
  IOReturn reportMaxValidBlock(UInt64 *) override;
  IOReturn reportMediaState(bool *, bool *) override;
  IOReturn reportEjectability(bool *) override;
  IOReturn reportRemovability(bool *) override;
  IOReturn reportWriteProtection(bool *) override;
  IOReturn getWriteCacheState(bool *) override;
  IOReturn setWriteCacheState(bool) override { return kIOReturnUnsupported; }
  IOReturn doSynchronizeCache() override;
  IOReturn doSynchronize(UInt64, UInt64, IOOptionBits) override { return doSynchronizeCache(); }
  IOReturn doAsyncReadWrite(IOMemoryDescriptor *, UInt64, UInt64,
                           IOStorageAttributes *, IOStorageCompletion *) override;
};

OSDefineMetaClassAndStructors(NativeT70ExternalBlock, IOBlockStorageDevice)

IOService *NativeT70ExternalBlock::probe(IOService *provider, SInt32 *score)
{
  DiskHandoff handoff = {};
  if (!readHandoff(provider, handoff)) {
    return nullptr;
  }
  return IOBlockStorageDevice::probe(provider, score);
}

bool NativeT70ExternalBlock::attachUsb(const DiskHandoff &handoff)
{
  MUSB_HOST_CONFIG config = {};
  uint16_t port = 0, change = 0;
  if (!readFirmwareUsbRecord(config, port, change)) {
    IOLog("MT6789 MUSB: firmware handoff missing or port disconnected\n");
    return false;
  }
  // This driver is the only caller and holds gate_ during all published I/O.
  const MUSB_HOST_IO io = {registers_, T70_USB_MUSB_SIZE,
    musbRead<uint8_t>, musbRead<uint16_t>, musbRead<uint32_t>,
    musbWrite<uint8_t>, musbWrite<uint16_t>, musbWrite<uint32_t>,
    musbNow, delay, claimMusb, leaveMusb, nullptr};
  MUSB_STATUS status = MusbHostInitialize(&usbHost_, &io, &config);
  if (status == MusbOk) status = MusbHostAdoptPortState(&usbHost_, port, change);
  if (status == MusbOk) status = MusbHostSetState(&usbHost_, MUSB_HOST_STATE_OPERATIONAL);
  if (status == MusbOk) {
    status = T70UsbDiskAttach(&usbDisk_, &usbHost_, static_cast<uint8_t>(handoff.hubPort),
                              static_cast<uint8_t>(handoff.interfaceNumber), buffer_);
  }
  if (status != MusbOk) {
    IOLog("MT6789 MUSB: boot disk enumeration failed (%d)\n", status);
    return false;
  }
  if (usbDisk_.LastLba != handoff.last || usbDisk_.BlockBytes != handoff.blockSize) {
    IOLog("MT6789 MUSB: capacity differs from the UEFI disk\n");
    return false;
  }
  return true;
}

bool NativeT70ExternalBlock::attachDisk(const DiskHandoff &handoff)
{
  gate_ = IOLockAlloc();
  buffer_ = static_cast<uint8_t *>(IOMalloc(readBufferBytes));
  if (!gate_ || !buffer_) return false;

  blockSize_ = handoff.blockSize;
  lastBlock_ = handoff.last;
  if (kind_ == T70_DISK_USB) {
    if (!attachUsb(handoff)) return false;
  }

  const IOReturn status = readChunk(handoff.probeLba, 1);
  if (status != kIOReturnSuccess) {
    IOLog("%s: UEFI sector reread failed (0x%x)\n", getProductString(), static_cast<unsigned>(status));
    return false;
  }
  if (crc32(0, buffer_, blockSize_) != handoff.probeCrc) {
    IOLog("%s: UEFI sector checksum differs after handoff\n", getProductString());
    return false;
  }

  IOLog("%s: matched UEFI sector %u, %llu sectors of %u bytes\n", getProductString(),
        handoff.probeLba, static_cast<unsigned long long>(lastBlock_) + 1, blockSize_);
  return true;
}

IOReturn NativeT70ExternalBlock::readChunk(uint32_t block, uint16_t count)
{
  if (kind_ == T70_DISK_USB) {
    return readUsbResult(T70UsbDiskRead(&usbDisk_, block, count, buffer_, readBufferBytes));
  }
  const T70_SD_IO io = {registers_, readMmio<uint32_t>, readMmio<uint8_t>, writeMmio<uint32_t>, delay};
  return readSdResult(T70SdPioRead(&io, lastBlock_, block, count, buffer_));
}

bool NativeT70ExternalBlock::publishRestore()
{
  using namespace MT6789;
  // The device tree explicitly selects the SHNGROOT transport. Missing or
  // malformed media must never silently fall back to the flat GPT layout.
  if (blockSize_ != 512 || lastBlock_ < 34 || readChunk(1, 33) != kIOReturnSuccess) return false;
  const uint32_t checksum = restoreU32(buffer_ + 16);
  memset(buffer_ + 16, 0, 4);
  RestoreWindow data = {}, windows[2] = {};
  if (memcmp(buffer_, "EFI PART", 8) || restoreU32(buffer_ + 12) != 92 ||
      restoreU64(buffer_ + 24) != 1 || restoreU64(buffer_ + 72) != 2 ||
      restoreU32(buffer_ + 80) != 128 || restoreU32(buffer_ + 84) != 128 ||
      crc32(0, buffer_, 92) != checksum || crc32(0, buffer_ + 512, 16384) != restoreU32(buffer_ + 88) ||
      !locateUserdata(buffer_, lastBlock_, data)) return false;
  if (readChunk(data.first, 8) != kIOReturnSuccess) return false;
  const uint8_t expected[32] = {
    0xbc,0x90,0x8a,0x6c,0xf6,0x64,0x91,0x05,0x50,0x77,0x79,0x85,0x50,0x66,0x0f,0x40,
    0x12,0x8b,0xfe,0x6d,0xce,0x2f,0xdc,0x0d,0xb5,0x6e,0x6a,0xf9,0x65,0x11,0x20,0x8d};
  uint8_t actual[32];
  SHA256_CTX ctx;
  SHA256_Init(&ctx);
  SHA256_Update(&ctx, buffer_, 4096);
  SHA256_Final(actual, &ctx);
  if (memcmp(actual, expected, sizeof(actual)) || !parseRestore(buffer_, data, windows)) return false;
  for (unsigned i = 0; i < 2; ++i) {
    if (readChunk(windows[i].first, 2) != kIOReturnSuccess ||
        (i ? memcmp(buffer_ + 32, "NXSB", 4) : memcmp(buffer_ + 512, "EFI PART", 8))) return false;
  }
  NativeT70ExternalBlock *children[2] = {};
  for (unsigned i = 0; i < 2; ++i) {
    auto *disk = new NativeT70ExternalBlock;
    if (!disk || !disk->init(nullptr) || !disk->attach(this)) {
      if (disk) disk->release();
      if (children[0]) {
        children[0]->IOBlockStorageDevice::stop(this);
        children[0]->detach(this);
        children[0]->release();
      }
      return false;
    }
    disk->kind_ = kind_;
    disk->host_ = this;
    retain();
    disk->window_ = windows[i];
    disk->blockSize_ = blockSize_;
    disk->lastBlock_ = windows[i].count - 1;
    disk->setName(i ? "SystemOS" : "OS");
    if (!disk->IOBlockStorageDevice::start(this)) {
      disk->detach(this);
      disk->release();
      if (children[0]) {
        children[0]->IOBlockStorageDevice::stop(this);
        children[0]->detach(this);
        children[0]->release();
      }
      return false;
    }
    children[i] = disk;
    disk->setProperty(kIOMaximumBlockCountReadKey, readBufferBytes / blockSize_, 32);
  }
  __atomic_store_n(&online_, true, __ATOMIC_RELEASE);
  for (auto *child : children) {
    __atomic_store_n(&child->online_, true, __ATOMIC_RELEASE);
    IOLog("%s: SHNGROOT %s LBA %u, %u sectors, read-only\n", getProductString(), child->getName(),
          child->window_.first, child->window_.count);
    child->registerService();
    child->release();
  }
  return true;
}

bool NativeT70ExternalBlock::start(IOService *provider)
{
  DiskHandoff handoff = {};
  if (!readHandoff(provider, handoff) || !IOBlockStorageDevice::start(provider)) {
    return false;
  }
  const bool usb = handoff.kind == T70_DISK_USB;
  const uint64_t address = usb ? T70_USB_MUSB_BASE : T70_SD_MSDC_BASE;
  const uint64_t bytes = usb ? T70_USB_MUSB_SIZE : T70_SD_MSDC_SIZE;
  const bool legacy = provider == IOService::getResourceService();
  registers_ = legacy ? mapRegisters(address, bytes, 0) : T70::mapRange(provider, 0, address, bytes, 0);
  kind_ = handoff.kind;
  setName(getProductString());
  IOLog("%s: controller %s at 0x%llx, UEFI LBA %u\n",
        getProductString(), provider->getName(), address, handoff.probeLba);
  if (!registers_ || !attachDisk(handoff)) {
    releaseResources();
    IOBlockStorageDevice::stop(provider);
    return false;
  }
  auto *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
  const bool restore = chosen && chosen->getProperty("unixnu-userdata");
  OSSafeReleaseNULL(chosen);
  if (restore) {
    if (publishRestore()) return true;
    IOLog("%s: refused invalid SHNGROOT image or missing disk service\n", getProductString());
    releaseResources();
    IOBlockStorageDevice::stop(provider);
    return false;
  }
  setProperty(kIOMaximumBlockCountReadKey, readBufferBytes / blockSize_, 32);
  __atomic_store_n(&online_, true, __ATOMIC_RELEASE);
  registerService();
  return true;
}

void NativeT70ExternalBlock::stop(IOService *provider)
{
  if (host_) __atomic_store_n(&online_, false, __ATOMIC_RELEASE);
  if (gate_) {
    IOLockLock(gate_);
    __atomic_store_n(&online_, false, __ATOMIC_RELEASE);
    IOLockUnlock(gate_);
  }
  IOBlockStorageDevice::stop(provider);
}

void NativeT70ExternalBlock::releaseResources()
{
  if (buffer_) {
    IOFree(buffer_, readBufferBytes);
    buffer_ = nullptr;
  }
  if (gate_) {
    IOLockFree(gate_);
    gate_ = nullptr;
  }
  OSSafeReleaseNULL(registers_);
  OSSafeReleaseNULL(host_);
}

void NativeT70ExternalBlock::free()
{
  releaseResources();
  IOBlockStorageDevice::free();
}

IOReturn NativeT70ExternalBlock::reportBlockSize(UInt64 *size)
{
  if (!size) {
    return kIOReturnBadArgument;
  }
  *size = blockSize_;
  return kIOReturnSuccess;
}

IOReturn NativeT70ExternalBlock::reportMaxValidBlock(UInt64 *block)
{
  if (!block) {
    return kIOReturnBadArgument;
  }
  if (!__atomic_load_n(&online_, __ATOMIC_ACQUIRE)) {
    return kIOReturnNotReady;
  }
  *block = lastBlock_;
  return kIOReturnSuccess;
}

IOReturn NativeT70ExternalBlock::reportMediaState(bool *present, bool *changed)
{
  if (!present) {
    return kIOReturnBadArgument;
  }
  *present = __atomic_load_n(&online_, __ATOMIC_ACQUIRE);
  if (changed) {
    *changed = false;
  }
  return kIOReturnSuccess;
}

IOReturn NativeT70ExternalBlock::reportEjectability(bool *value)
{
  if (!value) {
    return kIOReturnBadArgument;
  }
  *value = false;
  return kIOReturnSuccess;
}

IOReturn NativeT70ExternalBlock::reportRemovability(bool *value)
{
  if (!value) {
    return kIOReturnBadArgument;
  }
  // The disk identity is fixed for the lifetime of this service.
  *value = false;
  return kIOReturnSuccess;
}

IOReturn NativeT70ExternalBlock::reportWriteProtection(bool *value)
{
  if (!value) {
    return kIOReturnBadArgument;
  }
  *value = true;
  return kIOReturnSuccess;
}

IOReturn NativeT70ExternalBlock::getWriteCacheState(bool *value)
{
  if (!value) {
    return kIOReturnBadArgument;
  }
  *value = false;
  return kIOReturnSuccess;
}

IOReturn NativeT70ExternalBlock::doSynchronizeCache()
{
  return __atomic_load_n(&online_, __ATOMIC_ACQUIRE) ? kIOReturnSuccess : kIOReturnNotReady;
}

IOReturn NativeT70ExternalBlock::doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 count,
                                          IOStorageAttributes *, IOStorageCompletion *completion)
{
  if (!buffer || !completion || !completion->action || count == 0) {
    return kIOReturnBadArgument;
  }
  if (buffer->getDirection() != kIODirectionIn) {
    return kIOReturnNotWritable;
  }
  if (!__atomic_load_n(&online_, __ATOMIC_ACQUIRE)) {
    return kIOReturnNotReady;
  }
  if (block > lastBlock_ || count - 1 > lastBlock_ - block ||
      count > buffer->getLength() / blockSize_) {
    return kIOReturnBadArgument;
  }

  uint64_t transferred = 0;
  IOReturn status = kIOReturnNotReady;
  auto *source = host_ ? host_ : this;
  block += window_.first;
  IOLockLock(source->gate_);
  if (__atomic_load_n(&source->online_, __ATOMIC_RELAXED) && __atomic_load_n(&online_, __ATOMIC_RELAXED)) {
    const uint32_t limit = static_cast<uint32_t>(readBufferBytes / blockSize_);
    while (count != 0) {
      const uint16_t chunk = static_cast<uint16_t>(count > limit ? limit : count);
      status = source->readChunk(static_cast<uint32_t>(block), chunk);
      if (status != kIOReturnSuccess) {
        // Do not issue further commands against a card in an uncertain transfer state.
        __atomic_store_n(&source->online_, false, __ATOMIC_RELEASE);
        IOLog("%s: read failed at LBA %llu (0x%x)\n", getProductString(),
              static_cast<unsigned long long>(block), static_cast<unsigned>(status));
        break;
      }
      const size_t bytes = chunk * blockSize_;
      const size_t copied = buffer->writeBytes(transferred, source->buffer_, bytes);
      transferred += copied;
      if (copied != bytes) {
        status = kIOReturnIOError;
        break;
      }
      block += chunk;
      count -= chunk;
    }
  }
  IOLockUnlock(source->gate_);
  completion->action(completion->target, completion->parameter, status, transferred);
  return kIOReturnSuccess;
}

// Accept only the 21H461 SystemOS volume on the second read-only child of
// the boot transport. A similarly named volume on another disk cannot match.
extern "C" int mt6789_systemos_volume(dev_t *selected, char *path, size_t capacity)
{
  const char *uuid = "8846FE78-2910-4297-AF97-D59BB6F8FC16";
  if (!selected || !path || capacity < 7) return EINVAL;
  *selected = NODEV;
  for (unsigned trial = 0; trial < 200; ++trial) {
    auto *match = IOService::serviceMatching("IOMedia");
    if (!match) return ENOMEM;
    auto *iter = IOService::getMatchingServices(match);
    match->release();
    unsigned count = 0;
    while (iter) {
      auto *item = iter->getNextObject();
      if (!item) break;
      auto *media = OSDynamicCast(IOService, item);
      if (!media) continue;
      auto *id = OSDynamicCast(OSString, media->getProperty("UUID"));
      if (!id || !id->isEqualTo(uuid)) continue;
      ++count;
      auto *name = OSDynamicCast(OSString, media->getProperty(kIOBSDNameKey));
      auto *maj = OSDynamicCast(OSNumber, media->getProperty(kIOBSDMajorKey));
      auto *min = OSDynamicCast(OSNumber, media->getProperty(kIOBSDMinorKey));
      if (!name || !maj || !min || maj->unsigned64BitValue() > 255 || min->unsigned64BitValue() > 0xffffff ||
          name->getLength() < 5 || name->getLength() >= capacity - 5 ||
          strncmp(name->getCStringNoCopy(), "disk", 4) || strchr(name->getCStringNoCopy(), '/')) continue;
      IOService *parent = media;
      for (unsigned depth = 0; parent && depth < 64; ++depth, parent = parent->getProvider()) {
        auto *block = OSDynamicCast(NativeT70ExternalBlock, parent);
        if (!block) continue;
        if (block->systemOS()) {
          *selected = makedev(maj->unsigned32BitValue(), min->unsigned32BitValue());
          snprintf(path, capacity, "/dev/%s", name->getCStringNoCopy());
        }
        break;
      }
    }
    OSSafeReleaseNULL(iter);
    if (count > 1) return EEXIST;
    if (*selected != NODEV) return 0;
    IOSleep(50);
  }
  return ETIMEDOUT;
}
