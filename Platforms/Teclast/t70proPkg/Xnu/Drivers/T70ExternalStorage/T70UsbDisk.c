/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "T70UsbDisk.h"
#include <stdbool.h>

enum {
  SetupTimeoutMs = 1000,
  BulkTimeoutMs = 3000,
  DescDevice = 1,
  DescConfig = 2,
  DescInterface = 4,
  DescEndpoint = 5,
  DescHub = 0x29,
  PortPower = 8,
  PortReset = 4,
  ChangePortReset = 20,
  ClassMassStorage = 8,
  ClassHub = 9,
  SubclassScsi = 6,
  ProtocolBot = 0x50
};

typedef struct {
  MUSB_HOST *Host;
  MUSB_HOST_ROUTE Route;
  uint8_t Address;
  uint8_t Speed;
  uint8_t MaxPacket;
} USB_TARGET;

typedef struct {
  uint8_t In;
  uint8_t Out;
  uint16_t InPacket;
  uint16_t OutPacket;
} USB_PIPES;

static uint16_t Le16(const uint8_t *p)
{
  return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t Le32(const uint8_t *p)
{
  return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t Be32(const uint8_t *p)
{
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void PutLe32(uint8_t *p, uint32_t v)
{
  for (unsigned i = 0; i < 4; i++) {
    p[i] = (uint8_t)(v >> (i * 8));
  }
}

static MUSB_STATUS Control(USB_TARGET *Target, uint8_t Type, uint8_t Request,
                           uint16_t Value, uint16_t Index, uint8_t *Data, uint16_t Length)
{
  const uint8_t Setup[8] = {
    Type, Request, (uint8_t)Value, (uint8_t)(Value >> 8), (uint8_t)Index, (uint8_t)(Index >> 8),
    (uint8_t)Length, (uint8_t)(Length >> 8)
  };
  uint32_t Actual = 0;
  MUSB_STATUS Status = MusbHostControlTransferRouted(
    Target->Host, Target->Address, Target->Speed, Target->MaxPacket, Setup,
    Data, Length, SetupTimeoutMs, &Target->Route, &Actual);
  return Status == MusbOk && Actual != Length ? MusbProtocolError : Status;
}

static MUSB_STATUS AddressDevice(USB_TARGET *Target, uint8_t Address, uint8_t *Configs)
{
  uint8_t Device[18];
  if (Target->Speed != MUSB_SPEED_HIGH && Target->Speed != MUSB_SPEED_FULL) {
    return MusbUnsupported;
  }
  Target->MaxPacket = Target->Speed == MUSB_SPEED_HIGH ? 64 : 8;
  MUSB_STATUS Status = Control(Target, 0x80, 6, DescDevice << 8, 0, Device, 8);
  if (Status != MusbOk) {
    return Status;
  }
  if (Device[0] != sizeof(Device) || Device[1] != DescDevice ||
      (Device[7] != 64 && (Target->Speed == MUSB_SPEED_HIGH ||
                          (Device[7] != 8 && Device[7] != 16 && Device[7] != 32)))) {
    return MusbProtocolError;
  }
  Target->MaxPacket = Device[7];
  Status = Control(Target, 0x00, 5, Address, 0, NULL, 0);
  if (Status != MusbOk) {
    return Status;
  }
  Target->Address = Address;
  Target->Host->Io.DelayUs(Target->Host->Io.Context, 10000);
  Status = Control(Target, 0x80, 6, DescDevice << 8, 0, Device, sizeof(Device));
  if (Status != MusbOk) {
    return Status;
  }
  if (Device[0] != sizeof(Device) || Device[1] != DescDevice || Device[17] == 0) {
    return MusbProtocolError;
  }
  *Configs = Device[17];
  return MusbOk;
}

static bool GetPipes(const uint8_t *Data, uint16_t Bytes, uint8_t Iface, bool Hub,
                     uint16_t MaxPacket, USB_PIPES *Pipes)
{
  bool Selected = false;
  bool Found = false;
  USB_PIPES Result = {0};
  for (uint16_t Offset = Data[0]; Offset < Bytes;) {
    const uint8_t *Desc = Data + Offset;
    const uint8_t Len = Desc[0];
    if (Len < 2 || Len > Bytes - Offset) {
      return false;
    }
    if (Desc[1] == DescInterface) {
      if (Len < 9) {
        return false;
      }
      Selected = Desc[3] == 0 && (Hub ? (Desc[5] == ClassHub && Desc[6] == 0 && Desc[7] <= 2) :
        (Desc[2] == Iface && Desc[5] == ClassMassStorage && Desc[6] == SubclassScsi &&
         Desc[7] == ProtocolBot));
      if (Selected && Found) {
        return false;
      }
      Found |= Selected;
    } else if (Selected && !Hub && Desc[1] == DescEndpoint) {
      if (Len < 7 || (Desc[3] & 3U) != 2 || (Desc[2] & 0x70U) != 0 ||
          (Desc[2] & 0xfU) == 0) {
        return false;
      }
      const uint16_t Packet = Le16(Desc + 4);
      if (Packet == 0 || Packet > MaxPacket) {
        return false;
      }
      if ((Desc[2] & 0x80U) != 0) {
        if (Result.In != 0) return false;
        Result.In = Desc[2];
        Result.InPacket = Packet;
      } else {
        if (Result.Out != 0) return false;
        Result.Out = Desc[2];
        Result.OutPacket = Packet;
      }
    }
    Offset = (uint16_t)(Offset + Len);
  }
  if (Found && (Hub || (Result.In != 0 && Result.Out != 0))) {
    *Pipes = Result;
    return true;
  }
  return false;
}

static MUSB_STATUS Configure(USB_TARGET *Target, uint8_t Configs, uint8_t Interface,
                             bool Hub, uint8_t *Scratch, USB_PIPES *Pipes)
{
  if (Configs > 8) {
    return MusbUnsupported;
  }
  for (uint8_t Index = 0; Index < Configs; Index++) {
    uint16_t Value = (uint16_t)((DescConfig << 8) | Index);
    MUSB_STATUS Status = Control(Target, 0x80, 6, Value, 0, Scratch, 9);
    if (Status != MusbOk) {
      return Status;
    }
    const uint16_t Length = Le16(Scratch + 2);
    if (Scratch[0] != 9 || Scratch[1] != DescConfig || Length < 9 ||
        Length > T70_DISK_MAX_BLOCK_BYTES) {
      return MusbProtocolError;
    }
    Status = Control(Target, 0x80, 6, Value, 0, Scratch, Length);
    if (Status != MusbOk) {
      return Status;
    }
    if (Scratch[0] != 9 || Scratch[1] != DescConfig || Scratch[5] == 0 ||
        Le16(Scratch + 2) != Length) {
      return MusbProtocolError;
    }
    if (GetPipes(Scratch, Length, Interface, Hub,
                 Target->Speed == MUSB_SPEED_HIGH ? 512 : 64, Pipes)) {
      return Control(Target, 0x00, 9, Scratch[5], 0, NULL, 0);
    }
  }
  return MusbUnsupported;
}

static MUSB_STATUS EnableHubPort(USB_TARGET *Hub, uint8_t Port, uint8_t *Speed,
                                 uint32_t *Detail)
{
  // Devices with up to 7 ports have a 9 byte hub descriptor. Read the fixed prefix.
  uint8_t Data[7] = {0};
  if (Detail) *Detail = 0;
  MUSB_STATUS Status = Control(Hub, 0xa0, 6, DescHub << 8, 0, Data, sizeof(Data));
  if (Status != MusbOk) {
    if (Detail) *Detail = 0x01000000U | (uint32_t)Status;
    return Status;
  }
  if (Data[0] < 9 || Data[1] != DescHub || Port > Data[2]) {
    if (Detail) *Detail = 0x02000000U | ((uint32_t)Data[0] << 16) |
                          ((uint32_t)Data[1] << 8) | Data[2];
    return MusbUnsupported;
  }
  const uint32_t PowerDelay = 1000U + 2000U * Data[5];
  Status = Control(Hub, 0x23, 3, PortPower, Port, NULL, 0);
  if (Status != MusbOk) {
    if (Detail) *Detail = 0x03000000U | (uint32_t)Status;
    return Status;
  }
  Hub->Host->Io.DelayUs(Hub->Host->Io.Context, PowerDelay);
  Status = Control(Hub, 0x23, 3, PortReset, Port, NULL, 0);
  if (Status != MusbOk) {
    if (Detail) *Detail = 0x04000000U | (uint32_t)Status;
    return Status;
  }
  uint16_t LastState = 0;
  for (unsigned Attempt = 0; Attempt < 25; Attempt++) {
    Hub->Host->Io.DelayUs(Hub->Host->Io.Context, 20000);
    Status = Control(Hub, 0xa3, 0, 0, Port, Data, 4);
    if (Status != MusbOk) {
      if (Detail) *Detail = 0x05000000U | (uint32_t)Status;
      return Status;
    }
    uint16_t State = LastState = Le16(Data);
    if ((State & (MUSB_PORT_CONNECTION | MUSB_PORT_ENABLE | MUSB_PORT_RESET)) ==
          (MUSB_PORT_CONNECTION | MUSB_PORT_ENABLE)) {
      *Speed = (State & MUSB_PORT_HIGH_SPEED) != 0 ? MUSB_SPEED_HIGH :
               (State & MUSB_PORT_LOW_SPEED) != 0 ? MUSB_SPEED_LOW : MUSB_SPEED_FULL;
      Status = Control(Hub, 0x23, 1, ChangePortReset, Port, NULL, 0);
      if (Status != MusbOk && Detail) *Detail = 0x06000000U | (uint32_t)Status;
      return Status;
    }
  }
  if (Detail) *Detail = 0x07000000U | LastState;
  return MusbTimeout;
}

static MUSB_STATUS Bulk(T70_USB_DISK *Disk, bool In, uint8_t *Data, uint32_t Bytes, uint32_t *Actual)
{
  return MusbHostDataTransferRouted(Disk->Host, MUSB_TRANSFER_BULK, Disk->Address,
    In ? Disk->InPipe : Disk->OutPipe, Disk->Speed, In ? Disk->InPacketBytes : Disk->OutPacketBytes,
    0, Data, Bytes, In ? &Disk->InToggle : &Disk->OutToggle, BulkTimeoutMs, &Disk->Route, Actual);
}

static MUSB_STATUS ClearBulkStall(T70_USB_DISK *Disk, uint8_t MaxPacket, bool In)
{
  USB_TARGET Target = {Disk->Host, Disk->Route, Disk->Address, Disk->Speed, MaxPacket};
  MUSB_STATUS Status = Control(&Target, 0x02, 1, 0, In ? Disk->InPipe : Disk->OutPipe, NULL, 0);
  if (Status == MusbOk) {
    *(In ? &Disk->InToggle : &Disk->OutToggle) = 0;
  }
  return Status;
}

static MUSB_STATUS ScsiCommand(T70_USB_DISK *Disk, uint8_t MaxPacket, const uint8_t *Cdb,
                               uint8_t CdbBytes, bool DataIn, uint8_t *Data, uint32_t Bytes,
                               uint32_t *Transferred)
{
  uint8_t Cbw[31] = {0};
  uint8_t Csw[13];
  uint32_t Actual = 0;
  uint32_t DataBytes = 0;
  const uint32_t Tag = ++Disk->Tag;
  *Transferred = 0;

  PutLe32(Cbw, 0x43425355U);
  PutLe32(Cbw + 4, Tag);
  PutLe32(Cbw + 8, Bytes);
  Cbw[12] = Bytes != 0 && DataIn ? 0x80 : 0;
  Cbw[14] = CdbBytes;
  for (uint8_t Index = 0; Index < CdbBytes; Index++) {
    Cbw[15 + Index] = Cdb[Index];
  }
  MUSB_STATUS Status = Bulk(Disk, false, Cbw, sizeof(Cbw), &Actual);
  if (Status != MusbOk || Actual != sizeof(Cbw)) {
    return Status != MusbOk ? Status : MusbProtocolError;
  }
  if (Bytes != 0) {
    Status = Bulk(Disk, DataIn, Data, Bytes, &DataBytes);
    if (Status == MusbStall) {
      Status = ClearBulkStall(Disk, MaxPacket, DataIn);
    }
    if (Status != MusbOk) {
      return Status;
    }
  }
  Status = Bulk(Disk, true, Csw, sizeof(Csw), &Actual);
  if (Status == MusbStall) {
    Status = ClearBulkStall(Disk, MaxPacket, true);
    if (Status == MusbOk) {
      Status = Bulk(Disk, true, Csw, sizeof(Csw), &Actual);
    }
  }
  if (Status != MusbOk) {
    return Status;
  }
  if (Actual != sizeof(Csw) || Le32(Csw) != 0x53425355U || Le32(Csw + 4) != Tag ||
      DataBytes > Bytes || Le32(Csw + 8) != Bytes - DataBytes || Csw[12] > 1) {
    return MusbProtocolError;
  }
  *Transferred = DataBytes;
  return Csw[12] == 0 ? MusbOk : MusbNotReady;
}

static MUSB_STATUS ReadCapacity(T70_USB_DISK *Disk, uint8_t MaxPacket)
{
  const uint8_t Ready[6] = {0x00};
  const uint8_t Sense[6] = {0x03, 0, 0, 0, 18};
  const uint8_t Capacity[10] = {0x25};
  uint8_t Data[18];
  uint32_t Actual;
  MUSB_STATUS Status = MusbNotReady;

  // A disk can report unit attention after USB reset. Use the ordinary SCSI readiness sequence.
  for (unsigned Attempt = 0; Attempt < 5; Attempt++) {
    Status = ScsiCommand(Disk, MaxPacket, Ready, sizeof(Ready), true, NULL, 0, &Actual);
    if (Status != MusbNotReady) {
      break;
    }
    Status = ScsiCommand(Disk, MaxPacket, Sense, sizeof(Sense), true, Data, sizeof(Data), &Actual);
    if (Status != MusbOk) {
      return Status;
    }
    Status = MusbNotReady;
    Disk->Host->Io.DelayUs(Disk->Host->Io.Context, 100000);
  }
  if (Status != MusbOk) {
    return Status;
  }
  Status = ScsiCommand(Disk, MaxPacket, Capacity, sizeof(Capacity), true, Data, 8, &Actual);
  if (Status != MusbOk) {
    return Status;
  }
  if (Actual != 8 || Be32(Data) == UINT32_MAX) {
    return MusbUnsupported;
  }
  Disk->LastLba = Be32(Data);
  Disk->BlockBytes = Be32(Data + 4);
  return Disk->BlockBytes == 512 || Disk->BlockBytes == T70_DISK_MAX_BLOCK_BYTES
    ? MusbOk : MusbUnsupported;
}

MUSB_STATUS T70UsbDiskAttach(T70_USB_DISK *Disk, MUSB_HOST *Host, uint8_t HubPort,
                            uint8_t Interface, uint8_t *Scratch)
{
  uint16_t PortStatus, PortChanges;
  uint8_t Configs, Address = 1;
  USB_TARGET Target = {0};
  USB_PIPES Pipes = {0};
  MUSB_STATUS Status;
  if (Disk) *Disk = (T70_USB_DISK){0};
  if (!Disk || !Host || !Scratch || HubPort > T70_USB_HUB_MAX_PORTS) {
    return MusbInvalid;
  }

  Disk->AttachStage = 1;
  Status = MusbHostSetPortFeature(Host, 0, MUSB_PORT_FEATURE_RESET);
  if (Status != MusbOk) return Status;
  Disk->AttachStage = 2;
  Status = MusbHostGetPortStatus(Host, 0, &PortStatus, &PortChanges);
  if (Status != MusbOk) return Status;
  if ((PortStatus & (MUSB_PORT_CONNECTION | MUSB_PORT_ENABLE)) !=
      (MUSB_PORT_CONNECTION | MUSB_PORT_ENABLE)) {
    return MusbDisconnected;
  }
  Target.Host = Host;
  Target.Speed = (PortStatus & MUSB_PORT_HIGH_SPEED) != 0 ? MUSB_SPEED_HIGH :
                 (PortStatus & MUSB_PORT_LOW_SPEED) != 0 ? MUSB_SPEED_LOW : MUSB_SPEED_FULL;
  if (HubPort != 0) {
    Disk->AttachStage = 3;
    if (Target.Speed != MUSB_SPEED_HIGH) return MusbUnsupported;
    Disk->AttachStage = 4;
    Status = AddressDevice(&Target, Address, &Configs);
    if (Status != MusbOk) return Status;
    Disk->AttachStage = 5;
    Status = Configure(&Target, Configs, 0, true, Scratch, &Pipes);
    if (Status != MusbOk) return Status;
    uint8_t Speed;
    Disk->AttachStage = 6;
    Status = EnableHubPort(&Target, HubPort, &Speed, &Disk->AttachDetail);
    if (Status != MusbOk) return Status;
    Target.Address = 0;
    Target.Speed = Speed;
    if (Speed == MUSB_SPEED_FULL) {
      Target.Route = (MUSB_HOST_ROUTE){Address, HubPort, 0, 0};
    }
    Address++;
  }

  Disk->AttachStage = 7;
  Status = AddressDevice(&Target, Address, &Configs);
  if (Status != MusbOk) return Status;
  Disk->AttachStage = 8;
  Status = Configure(&Target, Configs, Interface, false, Scratch, &Pipes);
  if (Status != MusbOk) return Status;
  *Disk = (T70_USB_DISK){
    .Host = Host, .Address = Address, .Speed = Target.Speed, .Route = Target.Route,
    .InPipe = Pipes.In, .OutPipe = Pipes.Out, .InPacketBytes = Pipes.InPacket,
    .OutPacketBytes = Pipes.OutPacket, .ControlPacketBytes = Target.MaxPacket,
    .AttachStage = 9, .AttachDetail = 0
  };
  Status = ReadCapacity(Disk, Target.MaxPacket);
  if (Status != MusbOk) return Status;
  Disk->AttachStage = 0;
  return MusbOk;
}

static MUSB_STATUS TransferBlocks(T70_USB_DISK *Disk, bool Read, uint32_t Lba,
                                  uint16_t Blocks, uint8_t *Buffer, uint32_t BufferBytes)
{
  if (!Disk || !Disk->Host || !Buffer || Disk->BlockBytes == 0 || Blocks == 0 ||
      Lba > Disk->LastLba || (uint32_t)Blocks - 1 > Disk->LastLba - Lba ||
      Blocks > BufferBytes / Disk->BlockBytes) {
    return MusbInvalid;
  }
  const uint8_t Cdb[10] = {
    Read ? 0x28 : 0x2a, 0, (uint8_t)(Lba >> 24), (uint8_t)(Lba >> 16),
    (uint8_t)(Lba >> 8), (uint8_t)Lba, 0, (uint8_t)(Blocks >> 8), (uint8_t)Blocks, 0
  };
  uint32_t Actual;
  const uint32_t Bytes = Blocks * Disk->BlockBytes;
  const MUSB_STATUS Status = ScsiCommand(Disk, Disk->ControlPacketBytes, Cdb, sizeof(Cdb),
                                         Read, Buffer, Bytes, &Actual);
  return Status == MusbOk && Actual != Bytes ? MusbProtocolError : Status;
}

MUSB_STATUS T70UsbDiskRead(T70_USB_DISK *Disk, uint32_t Lba, uint16_t Blocks,
                          uint8_t *Buffer, uint32_t BufferBytes)
{
  return TransferBlocks(Disk, true, Lba, Blocks, Buffer, BufferBytes);
}

#if defined(T70_QEMU_USB_WRITES)
MUSB_STATUS T70UsbDiskWrite(T70_USB_DISK *Disk, uint32_t Lba, uint16_t Blocks,
                           uint8_t *Buffer, uint32_t BufferBytes)
{
  return TransferBlocks(Disk, false, Lba, Blocks, Buffer, BufferBytes);
}

MUSB_STATUS T70UsbDiskSync(T70_USB_DISK *Disk)
{
  const uint8_t Cdb[10] = {0x35}; // SYNCHRONIZE CACHE(10), entire LUN
  uint32_t Actual;
  return ScsiCommand(Disk, Disk->ControlPacketBytes, Cdb, sizeof(Cdb), false, NULL, 0, &Actual);
}
#endif

bool T70UsbDecodeFirmwareRecord(const uint32_t Words[T70_USB_HANDOFF_WORDS],
                                MUSB_HOST_CONFIG *Config, uint16_t *Port, uint16_t *Changes)
{
  const uint32_t Flags = Words[2];
  const uint32_t Events = Words[11];
  const uint32_t PortStatus = Words[12];
  const uint32_t PortChanges = Words[13];
  const uint32_t PowerPath = Words[15];
  const uint32_t Required = MUSB_PORT_POWER | MUSB_PORT_CONNECTION;
  const uint32_t ValidPort = Required | MUSB_PORT_ENABLE | MUSB_PORT_LOW_SPEED | MUSB_PORT_HIGH_SPEED;
  const bool TypeC = Flags == MUSB_READY_REQUIRED &&
    ((Words[1] == 1 && PowerPath == 0) || (Words[1] == 2 && (PowerPath == 1 || PowerPath == 3)));
  const bool Hub = Flags == MUSB_READY_ID_LOW_REQUIRED && Words[1] == 2 && PowerPath == 2;

  if (Words[0] != 1 || (!TypeC && !Hub) || Words[3] != T70_USB_MUSB_BASE ||
      Words[4] != T70_USB_MUSB_SIZE || Words[5] != T70_USB_PHY_BASE ||
      Words[6] != T70_USB_PHY_SIZE || Words[7] != MUSB_HOST_GSIV ||
      Words[8] != MUSB_HOST_MAX_ENDPOINTS || Words[9] != MUSB_HOST_PORT_COUNT ||
      Words[10] != MUSB_HOST_FIFO_PROFILE ||
      (Events != MUSB_HOST_CONNECT_DISCONNECT_MASK &&
       Events != (MUSB_HOST_CONNECT_DISCONNECT_MASK | MUSB_HOST_RESUME_MASK)) ||
      (PortStatus & Required) != Required || (PortStatus & ~ValidPort) != 0 ||
      (PortStatus & (MUSB_PORT_LOW_SPEED | MUSB_PORT_HIGH_SPEED)) ==
        (MUSB_PORT_LOW_SPEED | MUSB_PORT_HIGH_SPEED) ||
      PortChanges > 0x1f || Words[14] != 1) {
    return false;
  }

  *Config = (MUSB_HOST_CONFIG){
    MUSB_HOST_CORE_REVISION, Flags, T70_USB_MUSB_SIZE, T70_USB_PHY_SIZE, MUSB_HOST_GSIV,
    (uint8_t)Words[8], (uint8_t)Words[9], (uint8_t)Words[10], (uint8_t)Events
  };
  *Port = (uint16_t)PortStatus;
  *Changes = (uint16_t)PortChanges;
  return true;
}
