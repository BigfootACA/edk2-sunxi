/** @file
  Allwinner sun60iw2 PCK-600 power domains as a device tree power-domain
  provider ("allwinner,sun60iw2-pck-600", child of the PCK syscon node,
  whose "reg" is the PCK-600 window). Domain N's PPU is at base + (N << 12);
  the specifier is the domain number (dt-bindings/power/sun60iw2-power.h).

  Per-domain set-up values from the vendor BSP
  (radxa/allwinner-bsp drivers/pm_domain/pck600_domains.c).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/ArmPpuLib.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define PCK_DOMAIN_STRIDE_SHIFT  12
#define PCK_MAX_DOMAINS          11
#define PCK_TIMEOUT_US           10000

STATIC CONST CHAR8 *CONST  mCompatibles[] = {
  "allwinner,sun60iw2-pck-600",
  NULL
};

typedef struct {
  FDT_POWER_DOMAIN_PROTOCOL    PowerDomain;
  UINTN                        Base;
  UINT32                       Configured;          // bitmap of domains set up
} SUN60I_PCK;

#define PCK_FROM_PD(a)  BASE_CR (a, SUN60I_PCK, PowerDomain)

/**
  Transition delays used by the vendor driver (pck600_domains.c:125-141,
  546-570), written once per domain before its first use.
**/
STATIC
VOID
ConfigureDomain (
  IN UINTN  Domain
  )
{
  MmioWrite32 (Domain + 0x170, 0x001F1F1F);
  MmioWrite32 (Domain + 0x174, 0x00001F1F);
  MmioWrite32 (Domain + 0xC00, 0x08080808);
  MmioWrite32 (Domain + 0xC04, 0x00000808);
  MmioWrite32 (Domain + 0xC10, 0x00000008);
}

STATIC
EFI_STATUS
EFIAPI
PckSet (
  IN FDT_POWER_DOMAIN_PROTOCOL  *This,
  IN CONST UINT32               *Cells,
  IN UINT32                     CellCount,
  IN BOOLEAN                    On
  )
{
  SUN60I_PCK  *Pck;
  UINTN       Domain;
  EFI_STATUS  Status;

  if ((CellCount != 1) || (Cells[0] >= PCK_MAX_DOMAINS)) {
    return EFI_INVALID_PARAMETER;
  }

  Pck    = PCK_FROM_PD (This);
  Domain = Pck->Base + ((UINTN)Cells[0] << PCK_DOMAIN_STRIDE_SHIFT);
  if ((Pck->Configured & (1U << Cells[0])) == 0) {
    ConfigureDomain (Domain);
    Pck->Configured |= 1U << Cells[0];
  }

  Status = ArmPpuSetPowerMode (Domain, On ? ARM_PPU_MODE_ON : ARM_PPU_MODE_OFF, PCK_TIMEOUT_US);
  DEBUG ((
    EFI_ERROR (Status) ? DEBUG_ERROR : DEBUG_INFO,
    "%a: domain %u %a: %r (PWSR 0x%x)\n",
    __func__,
    Cells[0],
    On ? "on" : "off",
    Status,
    MmioRead32 (Domain + ARM_PPU_PWSR)
    ));
  return Status;
}

STATIC
VOID
EFIAPI
PckReady (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN VOID        *Context
  )
{
  SUN60I_PCK  *Pck;
  UINT64      Base;
  UINT32      Phandle;
  EFI_HANDLE  Handle;
  EFI_STATUS  Status;

  Phandle = FdtDeviceGetPhandle (Fdt, Node);
  if ((Phandle == 0) || EFI_ERROR (FdtHelperGetReg (Fdt, FdtParentOffset (Fdt, Node), 0, &Base, NULL))) {
    DEBUG ((DEBUG_ERROR, "%a: no phandle or parent reg\n", __func__));
    return;
  }

  // The PPUs need their APB clock (R_PPU).
  Status = FdtDeviceEnableClocks (Fdt, Node, TRUE);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: clock: %r\n", __func__, Status));
    return;
  }

  Pck = AllocateZeroPool (sizeof (*Pck));
  if (Pck == NULL) {
    return;
  }

  Pck->Base                         = (UINTN)Base;
  Pck->PowerDomain.Header.Revision  = FDT_PROVIDER_REVISION;
  Pck->PowerDomain.Header.Phandle   = Phandle;
  Pck->PowerDomain.Set              = PckSet;

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (&Handle, &gFdtPowerDomainProtocolGuid, &Pck->PowerDomain, NULL);
  DEBUG ((DEBUG_INFO, "%a: PCK-600 @ 0x%lx (phandle 0x%x): %r\n", __func__, Base, Phandle, Status));
}

EFI_STATUS
EFIAPI
Sun60iPckDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID   *Fdt;
  INT32  Node;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  Node = FdtHelperFindCompatible (Fdt, -1, mCompatibles, NULL);
  if (Node < 0) {
    return EFI_NOT_FOUND;
  }

  return FdtDeviceWhenReady (Fdt, Node, PckReady, NULL);
}
