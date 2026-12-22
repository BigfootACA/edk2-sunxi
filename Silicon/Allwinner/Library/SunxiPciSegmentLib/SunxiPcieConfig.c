/** @file
  Config space of the Allwinner (DesignWare) PCIe root complexes.

  The root port's own header is the DBI window (bus BusMin, device 0
  only). Everything below goes through outbound iATU region 0 over the
  config window, re-targeted per bus / device / function (or, ECAM
  capable hosts, the static ECAM SunxiPcieDxe maps there): type 0 on the
  root port's secondary bus (device 0 only, it is a point-to-point link),
  type 1 beyond. With the link down, nothing is there.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <IndustryStandard/Pci.h>
#include <IndustryStandard/SunxiPcie.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/SunxiPcieHost.h>

#include "SunxiPciSegmentLibInternal.h"

STATIC SUNXI_PCIE_HOST_PROTOCOL  *mHosts;

typedef struct {
  UINT64    Dbi;
  UINT32    Type;
  UINT32    Target;
} ATU_CACHE;

STATIC ATU_CACHE  mAtu[4];

EFI_STATUS
EFIAPI
SunxiPciSegmentLibConstructor (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;

  Status = gBS->LocateProtocol (&gSunxiPcieHostProtocolGuid, NULL, (VOID **)&mHosts);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: no PCIe hosts: %r\n", __func__, Status));
    mHosts = NULL;
  }

  return EFI_SUCCESS;
}

STATIC
VOID
ProgramCfgWindow (
  IN SUNXI_PCIE_HOST  *Host,
  IN UINTN            HostIndex,
  IN UINT32           Type,
  IN UINT32           Target
  )
{
  UINT64  Atu;
  UINTN   Retry;

  if ((HostIndex < ARRAY_SIZE (mAtu)) && (mAtu[HostIndex].Dbi == Host->Dbi) &&
      (mAtu[HostIndex].Type == Type) && (mAtu[HostIndex].Target == Target))
  {
    return;
  }

  Atu = Host->Dbi + SUNXI_PCIE_ATU_OB (SUNXI_PCIE_ATU_REGION_CFG);
  MmioWrite32 (Atu + SUNXI_PCIE_ATU_LOWER_BASE, (UINT32)Host->Cfg.Cpu);
  MmioWrite32 (Atu + SUNXI_PCIE_ATU_UPPER_BASE, (UINT32)RShiftU64 (Host->Cfg.Cpu, 32));
  MmioWrite32 (Atu + SUNXI_PCIE_ATU_LIMIT, (UINT32)(Host->Cfg.Cpu + Host->Cfg.Size - 1));
  MmioWrite32 (Atu + SUNXI_PCIE_ATU_LOWER_TARGET, Target);
  MmioWrite32 (Atu + SUNXI_PCIE_ATU_UPPER_TARGET, 0);
  MmioWrite32 (Atu + SUNXI_PCIE_ATU_CR1, Type);
  MmioWrite32 (Atu + SUNXI_PCIE_ATU_CR2, SUNXI_PCIE_ATU_ENABLE);
  for (Retry = 0; Retry < 1000; Retry++) {
    if ((MmioRead32 (Atu + SUNXI_PCIE_ATU_CR2) & SUNXI_PCIE_ATU_ENABLE) != 0) {
      break;
    }
  }

  if (HostIndex < ARRAY_SIZE (mAtu)) {
    mAtu[HostIndex].Dbi    = Host->Dbi;
    mAtu[HostIndex].Type   = Type;
    mAtu[HostIndex].Target = Target;
  }
}

/**
  CPU address of a config register, 0 when no function can be there.
**/
STATIC
UINT64
CfgAddress (
  IN UINT64  Address
  )
{
  SUNXI_PCIE_HOST  *Host;
  UINTN            Index;
  UINT32           Segment;
  UINT8            Bus;
  UINT8            Dev;
  UINT8            Fn;
  UINT32           Reg;
  UINT8            Secondary;
  UINT8            Subordinate;

  if (mHosts == NULL) {
    return 0;
  }

  Segment = (UINT32)RShiftU64 (Address, 32) & 0xFFFF;
  Bus     = (UINT8)(Address >> 20);
  Dev     = (UINT8)((Address >> 15) & 0x1F);
  Fn      = (UINT8)((Address >> 12) & 0x7);
  Reg     = (UINT32)Address & 0xFFF;

  for (Index = 0; Index < mHosts->Count; Index++) {
    if (mHosts->Hosts[Index].Segment == Segment) {
      break;
    }
  }

  if (Index == mHosts->Count) {
    return 0;
  }

  Host = &mHosts->Hosts[Index];
  if ((Bus < Host->BusMin) || (Bus > Host->BusMax)) {
    return 0;
  }

  if (Bus == Host->BusMin) {
    return (Dev == 0) ? Host->Dbi + Reg : 0;
  }

  if ((MmioRead32 (Host->Dbi + SUNXI_PCIE_APP_LINK_STAT) & SUNXI_PCIE_LINK_UP) != SUNXI_PCIE_LINK_UP) {
    return 0;
  }

  Secondary   = MmioRead8 (Host->Dbi + PCI_BRIDGE_SECONDARY_BUS_REGISTER_OFFSET);
  Subordinate = MmioRead8 (Host->Dbi + PCI_BRIDGE_SUBORDINATE_BUS_REGISTER_OFFSET);
  if ((Bus < Secondary) || (Bus > Subordinate)) {
    return 0;
  }

  if (Host->Ecam) {
    //
    // Static ECAM (SunxiPcieDxe SetupEcam): only for the bus layout it maps.
    //
    if ((Secondary != Host->BusMin + 1) || ((Bus == Secondary) && (Dev != 0))) {
      return 0;
    }

    return Host->Cfg.Cpu + ((UINT64)Bus << 20) + ((UINT64)Dev << 15) + ((UINT64)Fn << 12) + Reg;
  }

  if (Bus == Secondary) {
    if (Dev != 0) {
      return 0;
    }

    ProgramCfgWindow (Host, Index, SUNXI_PCIE_ATU_TYPE_CFG0, SUNXI_PCIE_ATU_BDF (Bus, Dev, Fn));
  } else {
    ProgramCfgWindow (Host, Index, SUNXI_PCIE_ATU_TYPE_CFG1, SUNXI_PCIE_ATU_BDF (Bus, Dev, Fn));
  }

  return Host->Cfg.Cpu + Reg;
}

UINT32
SunxiPcieCfgRead (
  IN UINT64  Address,
  IN UINTN   Size
  )
{
  UINT64  Cpu;

  Cpu = CfgAddress (Address);
  if (Cpu == 0) {
    return MAX_UINT32;
  }

  switch (Size) {
    case 1:
      return MmioRead8 (Cpu);
    case 2:
      return MmioRead16 (Cpu);
    default:
      return MmioRead32 (Cpu);
  }
}

UINT32
SunxiPcieCfgWrite (
  IN UINT64  Address,
  IN UINTN   Size,
  IN UINT32  Value
  )
{
  UINT64  Cpu;

  Cpu = CfgAddress (Address);
  if (Cpu != 0) {
    switch (Size) {
      case 1:
        MmioWrite8 (Cpu, (UINT8)Value);
        break;
      case 2:
        MmioWrite16 (Cpu, (UINT16)Value);
        break;
      default:
        MmioWrite32 (Cpu, Value);
        break;
    }
  }

  return Value;
}
