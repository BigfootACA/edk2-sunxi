/** @file
  PCI host bridge description of the Allwinner PCIe root complexes that
  SunxiPcieDxe started (SUNXI_PCIE_HOST_PROTOCOL, a depex of this library,
  so PciHostBridgeDxe only runs once they are up).

  I/O: device ports 0..0xFFFF, reached through ArmPciCpuIo2Dxe at
  PcdPciIoTranslation (set by SunxiPcieDxe). Memory windows as the device
  tree "ranges" give them; Translation = device address - host address.
  DMA stays below 4 GiB (the PCIe master's reach above it is unproven).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <PiDxe.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PciHostBridgeLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/PciHostBridgeResourceAllocation.h>
#include <Protocol/PciRootBridgeIo.h>
#include <Protocol/SunxiPcieHost.h>

#pragma pack(1)
typedef struct {
  ACPI_HID_DEVICE_PATH        AcpiDevicePath;
  EFI_DEVICE_PATH_PROTOCOL    EndDevicePath;
} SUNXI_PCI_ROOT_BRIDGE_DEVICE_PATH;
#pragma pack ()

STATIC CONST SUNXI_PCI_ROOT_BRIDGE_DEVICE_PATH  mDevicePathTemplate = {
  {
    {
      ACPI_DEVICE_PATH,
      ACPI_DP,
      { (UINT8)sizeof (ACPI_HID_DEVICE_PATH), (UINT8)(sizeof (ACPI_HID_DEVICE_PATH) >> 8) }
    },
    EISA_PNP_ID (0x0A08),   // PCI Express root bridge
    0
  },
  {
    END_DEVICE_PATH_TYPE,
    END_ENTIRE_DEVICE_PATH_SUBTYPE,
    { END_DEVICE_PATH_LENGTH, 0 }
  }
};

STATIC
VOID
SetAperture (
  OUT PCI_ROOT_BRIDGE_APERTURE  *Aperture,
  IN  CONST SUNXI_PCIE_WINDOW   *Window,
  IN  UINT64                    MaxSize
  )
{
  UINT64  Size;

  Size = MIN (Window->Size, MaxSize);
  if (Size == 0) {
    Aperture->Base  = MAX_UINT64;   // empty: Base > Limit
    Aperture->Limit = 0;
    return;
  }

  Aperture->Base        = Window->Pci;
  Aperture->Limit       = Window->Pci + Size - 1;
  Aperture->Translation = Window->Pci - Window->Cpu;
}

PCI_ROOT_BRIDGE *
EFIAPI
PciHostBridgeGetRootBridges (
  UINTN  *Count
  )
{
  SUNXI_PCIE_HOST_PROTOCOL           *Hosts;
  SUNXI_PCIE_HOST                    *Host;
  PCI_ROOT_BRIDGE                    *Bridges;
  PCI_ROOT_BRIDGE                    *Bridge;
  SUNXI_PCI_ROOT_BRIDGE_DEVICE_PATH  *DevicePath;
  SUNXI_PCIE_WINDOW                  Io;
  UINTN                              Index;
  EFI_STATUS                         Status;

  *Count = 0;
  Status = gBS->LocateProtocol (&gSunxiPcieHostProtocolGuid, NULL, (VOID **)&Hosts);
  if (EFI_ERROR (Status) || (Hosts->Count == 0)) {
    return NULL;
  }

  Bridges = AllocateZeroPool (Hosts->Count * sizeof (PCI_ROOT_BRIDGE));
  if (Bridges == NULL) {
    return NULL;
  }

  for (Index = 0; Index < Hosts->Count; Index++) {
    Host   = &Hosts->Hosts[Index];
    Bridge = &Bridges[Index];

    DevicePath = AllocateCopyPool (sizeof (mDevicePathTemplate), &mDevicePathTemplate);
    if (DevicePath == NULL) {
      PciHostBridgeFreeRootBridges (Bridges, Index);
      return NULL;
    }

    DevicePath->AcpiDevicePath.UID = Host->Segment;

    Bridge->Segment               = Host->Segment;
    Bridge->Supports              = 0;
    Bridge->Attributes            = 0;
    Bridge->DmaAbove4G            = FALSE;
    Bridge->NoExtendedConfigSpace = FALSE;
    Bridge->ResourceAssigned      = FALSE;
    Bridge->AllocationAttributes  = 0;
    Bridge->Bus.Base              = Host->BusMin;
    Bridge->Bus.Limit             = Host->BusMax;

    //
    // I/O: the port number is the PCI address (SunxiPcieDxe puts the window
    // at ports 0..0xFFFF), ArmPciCpuIo2Dxe adds the CPU offset.
    //
    Io     = Host->Io;
    Io.Cpu = Io.Pci;
    SetAperture (&Bridge->Io, &Io, SIZE_64KB);
    SetAperture (&Bridge->Mem, &Host->Mem, MAX_UINT64);
    SetAperture (&Bridge->PMem, &Host->PMem, MAX_UINT64);
    SetAperture (&Bridge->MemAbove4G, &Host->Mem64, MAX_UINT64);
    SetAperture (&Bridge->PMemAbove4G, &Host->PMem, 0);
    if (Host->PMem.Size == 0) {
      Bridge->AllocationAttributes |= EFI_PCI_HOST_BRIDGE_COMBINE_MEM_PMEM;
    }

    if (Host->Mem64.Size != 0) {
      Bridge->AllocationAttributes |= EFI_PCI_HOST_BRIDGE_MEM64_DECODE;
    }

    Bridge->DevicePath = (EFI_DEVICE_PATH_PROTOCOL *)DevicePath;
    DEBUG ((
      DEBUG_INFO,
      "SunxiPciHostBridge: segment %u bus %u-%u link %a mem 0x%lx+0x%lx io 0x%lx+0x%lx\n",
      Host->Segment,
      Host->BusMin,
      Host->BusMax,
      Host->LinkUp ? "up" : "down",
      Host->Mem.Cpu,
      Host->Mem.Size,
      Host->Io.Cpu,
      Host->Io.Size
      ));
  }

  *Count = Hosts->Count;
  return Bridges;
}

VOID
EFIAPI
PciHostBridgeFreeRootBridges (
  PCI_ROOT_BRIDGE  *Bridges,
  UINTN            Count
  )
{
  UINTN  Index;

  if (Bridges == NULL) {
    return;
  }

  for (Index = 0; Index < Count; Index++) {
    if (Bridges[Index].DevicePath != NULL) {
      FreePool (Bridges[Index].DevicePath);
    }
  }

  FreePool (Bridges);
}

VOID
EFIAPI
PciHostBridgeResourceConflict (
  EFI_HANDLE  HostBridgeHandle,
  VOID        *Configuration
  )
{
  EFI_ACPI_ADDRESS_SPACE_DESCRIPTOR  *Descriptor;

  DEBUG ((DEBUG_ERROR, "SunxiPciHostBridge: PCI resource conflict\n"));
  for (Descriptor = Configuration; Descriptor->Desc == ACPI_ADDRESS_SPACE_DESCRIPTOR; Descriptor++) {
    DEBUG ((
      DEBUG_ERROR,
      "  type %u: length 0x%lx alignment 0x%lx\n",
      Descriptor->ResType,
      Descriptor->AddrLen,
      Descriptor->AddrRangeMax
      ));
  }
}
