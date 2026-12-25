/** @file
  A733 system DMA (allwinner,dma-v106): \_SB.DMA0 (RADXA140) and the CSRT
  group HalExtSunxiDma.dll registers from (layout checked against its
  csrt.c, which rejects anything else).

  Hand-off: reset released, bus and MBUS gates on, auto-gating set, owned
  channels 0-4 stopped, masked, non-secure and routed to the CPU. If the
  read-back disagrees or a channel stays busy nothing is published: a bad
  CSRT stops the boot. The controller is never reset.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include "Sunxi.h"
#include "AmlCode.h"

#define DMA_HID              "RADXA140"
#define DMA_NAME             "DMA0"
#define DMA_PATH             "\\_SB.DMA0"
#define DMA_MMIO_BASE        0x04601000
#define DMA_MMIO_BYTES       0x2000
#define DMA_GSIV             141
#define DMA_CHANNELS         16
#define DMA_DRQ_ENCODINGS    64
#define DMA_OWNED_MASK       0x001F          // hardware channels 0-4 = HAL logical channels 0-4
#define DMA_MAX_BLOCK        0x100000
#define DMA_IP_REVISION      0x0106

#define CCU_MBUS_GATE_EN     0x05E4          // bit 0: DMA0_MCLK_EN
#define CCU_DMA0_BGR         0x0704          // bit 0 gate, bit 16 reset de-asserted

#define DMA_SEC              0x0020
#define DMA_AUTO_GATE        0x0028
#define   DMA_AUTO_GATE_MCLK   BIT2
#define DMA_STA              0x0030
#define DMA_IRQ_CPU_EN       0x0034
#define DMA_IRQ_CPUS_EN      0x0038
#define DMA_CH(n)            (0x0100 + (n) * 0x40)
#define DMA_CH_EN            0x0000
#define DMA_CH_PAUSE         0x0004
#define DMA_CH_IRQ_EN        0x0034
#define DMA_CH_IRQ_PEND      0x0038
#define DMA_CH_IRQ_ALL       0xF

//
// CSRT wire format (Microsoft CSRT v2; group and descriptor headers as in
// the WDK's CSRT_RESOURCE_GROUP_HEADER / CSRT_RESOURCE_DESCRIPTOR_HEADER).
//
#define CSRT_SIGNATURE       SIGNATURE_32 ('C', 'S', 'R', 'T')
#define CSRT_REVISION        0
#define CSRT_VENDOR_RADX     SIGNATURE_32 ('R', 'A', 'D', 'X')   // 0x58444152
#define CSRT_DEVICE_DMA      0xA140
#define CSRT_RD_TYPE_DMA     3
#define CSRT_RD_SUBTYPE_DMA_CONTROLLER  1

#pragma pack(1)
typedef struct {
  UINT32    Length;
  UINT32    VendorId;
  UINT32    SubvendorId;
  UINT16    DeviceId;
  UINT16    SubdeviceId;
  UINT16    Revision;
  UINT16    Reserved;
  UINT32    SharedInfoLength;
} CSRT_GROUP_HEADER;

typedef struct {
  UINT16    FormatVersion;
  UINT16    Length;
  UINT32    Flags;
  UINT64    MmioBase;
  UINT32    MmioBytes;
  UINT32    Gsiv;
  UINT16    OwnedChannelMask;
  UINT8     ChannelCount;
  UINT8     DrqEncodingCount;
  UINT8     PayloadAddressBits;
  UINT8     LliAddressBits;
  UINT8     InterruptTrigger;     // 0 = level
  UINT8     InterruptPolarity;    // 0 = active high
  UINT32    MaxBlockBytes;
  UINT32    IpRevision;
} SUNXI_DMA_SHARED_INFO;

typedef struct {
  UINT32    Length;
  UINT16    Type;
  UINT16    Subtype;
  UINT32    Uid;
} CSRT_DESCRIPTOR_HEADER;

typedef struct {
  EFI_ACPI_DESCRIPTION_HEADER    Header;
  CSRT_GROUP_HEADER              Group;
  SUNXI_DMA_SHARED_INFO          Shared;
  CSRT_DESCRIPTOR_HEADER         Controller;
} SUNXI_DMA_CSRT;
#pragma pack()

ACPI_VERIFY (sizeof (CSRT_GROUP_HEADER) == 24, mCsrtGroupSize);
ACPI_VERIFY (sizeof (SUNXI_DMA_SHARED_INFO) == 40, mCsrtSharedSize);
ACPI_VERIFY (sizeof (CSRT_DESCRIPTOR_HEADER) == 12, mCsrtDescriptorSize);
ACPI_VERIFY (sizeof (SUNXI_DMA_CSRT) == 112, mCsrtSize);

//
// The HAL extension's endpoint table (drivers/bus/sunxi_dma/lli.c): the
// array index is the logical channel.
//
STATIC CONST UINT32  mDmaEndpointRequests[] = { 23, 24, 25, 26, 6 };

STATIC BOOLEAN  mDmaPublished;

STATIC
EFI_STATUS
FindBase (
  IN  CONST VOID   *Fdt,
  IN  CONST CHAR8  *Compatible,
  IN  UINT64       MinSize,
  OUT UINTN        *Base
  )
{
  INT32   Node;
  UINT64  Reg, Size;

  Node = FdtNodeOffsetByCompatible (Fdt, -1, Compatible);
  if ((Node < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Reg, &Size)) || (Size < MinSize)) {
    return EFI_NOT_FOUND;
  }

  *Base = (UINTN)Reg;
  return EFI_SUCCESS;
}

BOOLEAN
SunxiDmaChannelFor (
  IN  UINT32  Request,
  OUT UINT16  *Channel
  )
{
  UINTN  Index;

  if (!mDmaPublished) {
    return FALSE;
  }

  for (Index = 0; Index < ARRAY_SIZE (mDmaEndpointRequests); Index++) {
    if (mDmaEndpointRequests[Index] == Request) {
      *Channel = (UINT16)Index;
      return TRUE;
    }
  }

  return FALSE;
}

/**
  Clock the controller, take it out of reset and hand the channels in Mask
  over: stopped, interrupts masked and clear, non-secure, routed to the CPU.
**/
STATIC
EFI_STATUS
DmaHandOff (
  IN CONST VOID  *Fdt,
  IN UINTN       Base,
  IN UINT32      Mask
  )
{
  UINTN   Ccu, Channel;

  if (EFI_ERROR (FindBase (Fdt, "allwinner,sun60iw2-ccu", CCU_DMA0_BGR + 4, &Ccu))) {
    DEBUG ((DEBUG_ERROR, "%a: CCU registers not found\n", __func__));
    return EFI_NOT_FOUND;
  }

  // Reset released before the bus gate opens (BSP sunxi-dma probe order).
  MmioOr32 (Ccu + CCU_DMA0_BGR, BIT16);
  MmioOr32 (Ccu + CCU_DMA0_BGR, BIT0);
  MmioOr32 (Ccu + CCU_MBUS_GATE_EN, BIT0);
  if (((MmioRead32 (Ccu + CCU_DMA0_BGR) & (BIT16 | BIT0)) != (BIT16 | BIT0)) ||
      ((MmioRead32 (Ccu + CCU_MBUS_GATE_EN) & BIT0) == 0))
  {
    DEBUG ((DEBUG_ERROR, "%a: DMA0 clocks stay off (BGR %08x, MBUS_GATE_EN %08x)\n", __func__,
      MmioRead32 (Ccu + CCU_DMA0_BGR), MmioRead32 (Ccu + CCU_MBUS_GATE_EN)));
    return EFI_DEVICE_ERROR;
  }

  MmioOr32 (Base + DMA_AUTO_GATE, DMA_AUTO_GATE_MCLK);
  for (Channel = 0; Channel < DMA_CHANNELS; Channel++) {
    if ((Mask & (1U << Channel)) == 0) {
      continue;
    }

    MmioWrite32 (Base + DMA_CH (Channel) + DMA_CH_PAUSE, 1);
    MmioWrite32 (Base + DMA_CH (Channel) + DMA_CH_EN, 0);
    MmioWrite32 (Base + DMA_CH (Channel) + DMA_CH_PAUSE, 0);
    MmioWrite32 (Base + DMA_CH (Channel) + DMA_CH_IRQ_EN, 0);
    MmioWrite32 (Base + DMA_CH (Channel) + DMA_CH_IRQ_PEND, DMA_CH_IRQ_ALL);
  }

  MmioOr32 (Base + DMA_SEC, Mask);
  MmioOr32 (Base + DMA_IRQ_CPU_EN, Mask);
  MmioAnd32 (Base + DMA_IRQ_CPUS_EN, ~Mask);

  if (((MmioRead32 (Base + DMA_SEC) & Mask) != Mask) ||
      ((MmioRead32 (Base + DMA_STA) & Mask) != 0) ||
      ((MmioRead32 (Base + DMA_IRQ_CPU_EN) & Mask) != Mask) ||
      ((MmioRead32 (Base + DMA_IRQ_CPUS_EN) & Mask) != 0))
  {
    DEBUG ((DEBUG_ERROR, "%a: channels 0x%x not handed over (SEC %08x STA %08x CPU %08x CPUS %08x)\n", __func__,
      Mask, MmioRead32 (Base + DMA_SEC), MmioRead32 (Base + DMA_STA),
      MmioRead32 (Base + DMA_IRQ_CPU_EN), MmioRead32 (Base + DMA_IRQ_CPUS_EN)));
    return EFI_ACCESS_DENIED;
  }

  DEBUG ((DEBUG_INFO, "%a: channels 0x%x handed over (BGR %08x, AUTO_GATE %08x)\n", __func__,
    Mask, MmioRead32 (Ccu + CCU_DMA0_BGR), MmioRead32 (Base + DMA_AUTO_GATE)));
  return EFI_SUCCESS;
}

EFI_STATUS
SunxiDmaHandOffChannel (
  IN  CONST VOID  *Fdt,
  IN  UINT32      Channel,
  OUT UINT64      *Window
  )
{
  UINTN       Base;
  EFI_STATUS  Status;

  if ((Channel >= DMA_CHANNELS) || ((DMA_OWNED_MASK & (1U << Channel)) != 0)) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // \_SB.DMA0 claims all of the controller's registers. Windows would refuse
  // one of two devices with overlapping memory.
  //
  if (mDmaPublished) {
    return EFI_ALREADY_STARTED;
  }

  Status = FindBase (Fdt, "allwinner,dma-v106", DMA_CH (Channel) + SUNXI_DMA_CHANNEL_WINDOW, &Base);
  if (!EFI_ERROR (Status)) {
    Status = DmaHandOff (Fdt, Base, 1U << Channel);
  }

  if (!EFI_ERROR (Status)) {
    *Window = Base + DMA_CH (Channel);
  }

  return Status;
}

STATIC
VOID
DmaAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER  Device, Resources, Extra;
  CONST VOID  *Fdt = Context->Fdt;
  UINT64      Base, Size;
  UINT32      Gsiv, Flags;
  UINTN       Count = 0;

  if (Index != 0) {
    DEBUG ((DEBUG_WARN, "%a: only DMA0 is described; %a skipped\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return;
  }

  //
  // The HAL extension accepts exactly this controller (dma.h); anything
  // else in the tree would only stop the boot.
  //
  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) || (Base != DMA_MMIO_BASE) || (Size != DMA_MMIO_BYTES) ||
      EFI_ERROR (AcpiDtGetInterrupt (Fdt, Node, 0, &Gsiv, &Flags)) || (Gsiv != DMA_GSIV))
  {
    DEBUG ((DEBUG_ERROR, "%a: %a is not the A733 DMA0 the HAL extension knows; not published\n", __func__,
      fdt_get_name (Fdt, Node, NULL)));
    return;
  }

  if (EFI_ERROR (DmaHandOff (Fdt, (UINTN)Base, DMA_OWNED_MASK))) {
    DEBUG ((DEBUG_ERROR, "%a: DMA0 and CSRT not published\n", __func__));
    return;
  }

  AmlBufferInit (&Resources);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)Base, (UINT32)Size);
  AmlGenRdInterrupt (&Resources, AML_RD_INT_CONSUMER, &Gsiv, 1);

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", DMA_HID);
  AmlGenNameInteger (&Device, "_UID", 0);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, DMA_NAME, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, DMA_NAME);
  mDmaPublished = TRUE;
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a) at 0x%lx/0x%lx, GSIV %u; CSRT follows\n", __func__, DMA_NAME, DMA_HID,
    fdt_get_name (Fdt, Node, NULL), Base, Size, Gsiv));

  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

EFI_STATUS
EFIAPI
GenerateCsrt (
  IN  CONST ACPI_CONTEXT           *Context,
  OUT EFI_ACPI_DESCRIPTION_HEADER  **Table
  )
{
  SUNXI_DMA_CSRT  *Csrt;

  if (!mDmaPublished) {
    return EFI_UNSUPPORTED;
  }

  Csrt = AllocateZeroPool (sizeof (*Csrt));
  if (Csrt == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  AcpiInitHeader (&Csrt->Header, CSRT_SIGNATURE, sizeof (*Csrt), CSRT_REVISION, ACPI_CREATOR_ID_EDK2);
  Csrt->Group.Length             = sizeof (Csrt->Group) + sizeof (Csrt->Shared) + sizeof (Csrt->Controller);
  Csrt->Group.VendorId           = CSRT_VENDOR_RADX;
  Csrt->Group.DeviceId           = CSRT_DEVICE_DMA;
  Csrt->Group.Revision           = 1;
  Csrt->Group.SharedInfoLength   = sizeof (Csrt->Shared);
  Csrt->Shared.FormatVersion     = 1;
  Csrt->Shared.Length            = sizeof (Csrt->Shared);
  Csrt->Shared.MmioBase          = DMA_MMIO_BASE;
  Csrt->Shared.MmioBytes         = DMA_MMIO_BYTES;
  Csrt->Shared.Gsiv              = DMA_GSIV;
  Csrt->Shared.OwnedChannelMask  = DMA_OWNED_MASK;
  Csrt->Shared.ChannelCount      = DMA_CHANNELS;
  Csrt->Shared.DrqEncodingCount  = DMA_DRQ_ENCODINGS;
  Csrt->Shared.PayloadAddressBits = 32;
  Csrt->Shared.LliAddressBits    = 32;
  Csrt->Shared.MaxBlockBytes     = DMA_MAX_BLOCK;
  Csrt->Shared.IpRevision        = DMA_IP_REVISION;
  Csrt->Controller.Length        = sizeof (Csrt->Controller);
  Csrt->Controller.Type          = CSRT_RD_TYPE_DMA;
  Csrt->Controller.Subtype       = CSRT_RD_SUBTYPE_DMA_CONTROLLER;
  Csrt->Controller.Uid           = 0;
  *Table = &Csrt->Header;
  return EFI_SUCCESS;
}

STATIC CONST CHAR8 *CONST  mDmaCompatible[] = {
  "allwinner,dma-v106",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiDma = {
  .Name       = "sunxi DMA (CSRT)",
  .Compatible = mDmaCompatible,
  .Add        = DmaAdd
};
