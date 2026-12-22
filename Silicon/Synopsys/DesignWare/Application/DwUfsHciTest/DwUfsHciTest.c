/** @file
  Replays a generic UFSHCI start-up (as storufs.sys runs it) on a DW UFS
  host and sends one NOP OUT, to find the DesignWare step it lacks.

    DwUfsHciTest <mmio base> [vs] [<list address>]

  "vs" restores the DW UniPro vendor attributes before link start-up. The
  firmware UFS driver is unusable afterwards: reset the board.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/IoLib.h>
#include <Library/UefiApplicationEntryPoint.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/ShellParameters.h>

//
// UFSHCI registers.
//
#define HCI_CAP      0x00
#define HCI_IS       0x20
#define   IS_UCCS    BIT10
#define HCI_HCS      0x30
#define   HCS_DP     BIT0
#define   HCS_UCRDY  BIT3
#define HCI_HCE      0x34
#define HCI_UTRLBA   0x50
#define HCI_UTRLBAU  0x54
#define HCI_UTRLDBR  0x58
#define HCI_UTRLRSR  0x60
#define HCI_UTMRLBA  0x70
#define HCI_UTMRLBAU 0x74
#define HCI_UTMRLRSR 0x80
#define HCI_UICCMD   0x90
#define HCI_UCMDARG1 0x94
#define HCI_UCMDARG2 0x98
#define HCI_UCMDARG3 0x9C

#define UIC_DME_GET          0x01
#define UIC_DME_SET          0x02
#define UIC_DME_LINKSTARTUP  0x16

#define TIMEOUT_US  1000000

//
// Attributes this test reads or writes.
//
typedef struct {
  UINT16    Id;
  CONST CHAR8 *Name;
} ATTR;

STATIC CONST ATTR  mAttrs[] = {
  { 0xD083, "VS_PowerState"           },
  { 0xD0C1, "VS_MphyDisable"          },
  { 0xD0A0, "VS_DebugSaveConfigTime"  },
  { 0xD0FB, "VS_ClkMuxSwitchingTimer" },
  { 0x4020, "T_ConnectionState"       },
  { 0x4025, "T_CPortFlags"            },
  { 0x1571, "PA_PWRMode"              },
  { 0x1560, "PA_ActiveTxDataLanes"    },
  { 0x1580, "PA_ActiveRxDataLanes"    },
  { 0x1568, "PA_TxGear"               },
  { 0x1583, "PA_RxGear"               },
};

STATIC UINTN  mBase;

STATIC
UINT32
HciRead (
  IN UINTN  Offset
  )
{
  return MmioRead32 (mBase + Offset);
}

STATIC
VOID
HciWrite (
  IN UINTN   Offset,
  IN UINT32  Value
  )
{
  MmioWrite32 (mBase + Offset, Value);
}

/**
  Wait until (register & Mask) == Value.
**/
STATIC
EFI_STATUS
HciWait (
  IN UINTN   Offset,
  IN UINT32  Mask,
  IN UINT32  Value
  )
{
  UINTN  Us;

  for (Us = 0; Us < TIMEOUT_US; Us += 10) {
    if ((HciRead (Offset) & Mask) == Value) {
      return EFI_SUCCESS;
    }

    gBS->Stall (10);
  }

  return EFI_TIMEOUT;
}

/**
  Run one UIC command. Returns the ConfigResultCode in *Result and
  UICCMDARG3 in *Arg3.
**/
STATIC
EFI_STATUS
Uic (
  IN  UINT32  Command,
  IN  UINT32  Arg1,
  IN  UINT32  Arg3,
  OUT UINT32  *Result,
  OUT UINT32  *Arg3Out OPTIONAL
  )
{
  EFI_STATUS  Status;

  Status = HciWait (HCI_HCS, HCS_UCRDY, HCS_UCRDY);
  if (EFI_ERROR (Status)) {
    Print (L"UIC 0x%02x: controller not ready (HCS 0x%x)\n", Command, HciRead (HCI_HCS));
    return Status;
  }

  HciWrite (HCI_IS, IS_UCCS);
  HciWrite (HCI_UCMDARG1, Arg1);
  HciWrite (HCI_UCMDARG2, 0);
  HciWrite (HCI_UCMDARG3, Arg3);
  HciWrite (HCI_UICCMD, Command);
  Status = HciWait (HCI_IS, IS_UCCS, IS_UCCS);
  if (EFI_ERROR (Status)) {
    Print (L"UIC 0x%02x: no completion (IS 0x%x)\n", Command, HciRead (HCI_IS));
    return Status;
  }

  HciWrite (HCI_IS, IS_UCCS);
  *Result = HciRead (HCI_UCMDARG2) & 0xFF;
  if (Arg3Out != NULL) {
    *Arg3Out = HciRead (HCI_UCMDARG3);
  }

  return EFI_SUCCESS;
}

STATIC
VOID
DmeSet (
  IN UINT16  Attr,
  IN UINT32  Value
  )
{
  UINT32  Result;

  if (!EFI_ERROR (Uic (UIC_DME_SET, (UINT32)Attr << 16, Value, &Result, NULL))) {
    Print (L"  set 0x%04x = 0x%x: result %u\n", Attr, Value, Result);
  }
}

STATIC
VOID
DumpAttrs (
  IN CONST CHAR16  *When
  )
{
  UINTN   Index;
  UINT32  Result;
  UINT32  Value;

  Print (L"Attributes %s:\n", When);
  for (Index = 0; Index < ARRAY_SIZE (mAttrs); Index++) {
    if (EFI_ERROR (Uic (UIC_DME_GET, (UINT32)mAttrs[Index].Id << 16, 0, &Result, &Value))) {
      return;
    }

    if (Result != 0) {
      Print (L"  %-24a (0x%04x): result %u\n", mAttrs[Index].Name, mAttrs[Index].Id, Result);
    } else {
      Print (L"  %-24a (0x%04x): 0x%x\n", mAttrs[Index].Name, mAttrs[Index].Id, Value);
    }
  }
}

STATIC
VOID
DumpHci (
  IN CONST CHAR16  *When
  )
{
  Print (
    L"HCI %s: HCS 0x%x HCE 0x%x IS 0x%x UTRLDBR 0x%x\n",
    When,
    HciRead (HCI_HCS),
    HciRead (HCI_HCE),
    HciRead (HCI_IS),
    HciRead (HCI_UTRLDBR)
    );
}

STATIC
EFI_STATUS
ResetAndLink (
  IN BOOLEAN  RestoreVendorAttrs
  )
{
  EFI_STATUS  Status;
  UINT32      Result;
  UINTN       Try;

  //
  // storufs!UfsHostControllerEnable: HCE = 0, wait, HCE = 1, wait.
  //
  HciWrite (HCI_HCE, 0);
  Status = HciWait (HCI_HCE, BIT0, 0);
  if (EFI_ERROR (Status)) {
    Print (L"HCE did not clear\n");
    return Status;
  }

  HciWrite (HCI_HCE, 1);
  Status = HciWait (HCI_HCE, BIT0, BIT0);
  if (EFI_ERROR (Status)) {
    Print (L"HCE did not set\n");
    return Status;
  }

  DumpHci (L"after HCE reset");
  DumpAttrs (L"after HCE reset");

  if (RestoreVendorAttrs) {
    Print (L"Restoring DesignWare vendor attributes:\n");
    DmeSet (0xD0C1, 0x00);    // VS_MphyDisable
    DmeSet (0xD0A0, 0x1B);    // VS_DebugSaveConfigTime
    DmeSet (0xD0FB, 0x0A);    // VS_ClkMuxSwitchingTimer
  }

  for (Try = 0; Try < 3; Try++) {
    Status = Uic (UIC_DME_LINKSTARTUP, 0, 0, &Result, NULL);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Print (L"DME_LINKSTARTUP try %u: result %u, HCS 0x%x\n", Try, Result, HciRead (HCI_HCS));
    if ((Result == 0) && ((HciRead (HCI_HCS) & HCS_DP) != 0)) {
      break;
    }
  }

  if (Try == 3) {
    return EFI_DEVICE_ERROR;
  }

  DumpAttrs (L"after link start-up");
  return EFI_SUCCESS;
}

/**
  Send one NOP OUT UPIU through transfer request slot 0.
**/
STATIC
EFI_STATUS
SendNopOut (
  IN EFI_PHYSICAL_ADDRESS  At
  )
{
  EFI_STATUS            Status;
  EFI_PHYSICAL_ADDRESS  Pages;
  UINT32                *Utrd;
  UINT8                 *Ucd;
  UINT32                Ocs;

  //
  // Page 0: transfer list, page 1: task management list, page 2: UCD.
  //
  Pages  = (At != 0) ? At : MAX_UINT32;
  Status = gBS->AllocatePages ((At != 0) ? AllocateAddress : AllocateMaxAddress, EfiBootServicesData, 3, &Pages);
  if (EFI_ERROR (Status)) {
    Print (L"Cannot allocate the lists at 0x%lx: %r\n", Pages, Status);
    return Status;
  }

  ZeroMem ((VOID *)(UINTN)Pages, 3 * EFI_PAGE_SIZE);
  Utrd = (UINT32 *)(UINTN)Pages;
  Ucd  = (UINT8 *)(UINTN)(Pages + 2 * EFI_PAGE_SIZE);

  //
  // UTRD as storufs builds it: CT = UFS storage, interrupt, OCS invalid,
  // response UPIU at dword 8 of the UCD (14 dwords), no PRDT.
  // The NOP OUT UPIU itself is all zeroes.
  //
  Utrd[0] = (1U << 28) | BIT24;
  Utrd[2] = 0x0F;
  Utrd[4] = (UINT32)(UINTN)Ucd;
  Utrd[5] = (UINT32)((UINTN)Ucd >> 32);
  Utrd[6] = (8U << 16) | 14;
  Utrd[7] = (0x16U << 16);
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)Pages, 3 * EFI_PAGE_SIZE);

  HciWrite (HCI_UTRLBA, (UINT32)Pages);
  HciWrite (HCI_UTRLBAU, (UINT32)(Pages >> 32));
  HciWrite (HCI_UTMRLBA, (UINT32)(Pages + EFI_PAGE_SIZE));
  HciWrite (HCI_UTMRLBAU, (UINT32)((Pages + EFI_PAGE_SIZE) >> 32));
  HciWrite (HCI_UTRLRSR, 1);
  HciWrite (HCI_UTMRLRSR, 1);
  HciWrite (HCI_IS, HciRead (HCI_IS));

  Print (L"NOP OUT: lists at 0x%lx, UCD at 0x%p\n", Pages, Ucd);
  HciWrite (HCI_UTRLDBR, 1);
  Status = HciWait (HCI_UTRLDBR, 1, 0);
  InvalidateDataCacheRange ((VOID *)(UINTN)Pages, 3 * EFI_PAGE_SIZE);
  Ocs = Utrd[2] & 0xFF;
  DumpHci (L"after NOP OUT");
  if (EFI_ERROR (Status)) {
    Print (L"NOP OUT: doorbell did not clear within 1 s, OCS 0x%x\n", Ocs);
    return Status;
  }

  Print (
    L"NOP OUT: OCS 0x%x, response transaction code 0x%02x (NOP IN is 0x20), response %02x\n",
    Ocs,
    Ucd[32],
    Ucd[32 + 6]
    );
  return ((Ocs == 0) && (Ucd[32] == 0x20)) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

EFI_STATUS
EFIAPI
DwUfsHciTestEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_SHELL_PARAMETERS_PROTOCOL  *Parameters;
  EFI_STATUS                     Status;
  BOOLEAN                        RestoreVendorAttrs;
  EFI_PHYSICAL_ADDRESS           At;
  UINTN                          Index;

  Status = gBS->HandleProtocol (ImageHandle, &gEfiShellParametersProtocolGuid, (VOID **)&Parameters);
  if (EFI_ERROR (Status) || (Parameters->Argc < 2) || (Parameters->Argc > 4)) {
    Print (L"usage: DwUfsHciTest <mmio base> [vs] [<list address>]\n");
    return EFI_INVALID_PARAMETER;
  }

  mBase              = StrHexToUintn (Parameters->Argv[1]);
  RestoreVendorAttrs = FALSE;
  At                 = 0;
  for (Index = 2; Index < Parameters->Argc; Index++) {
    if (StrCmp (Parameters->Argv[Index], L"vs") == 0) {
      RestoreVendorAttrs = TRUE;
    } else {
      At = StrHexToUint64 (Parameters->Argv[Index]);
      if ((At == 0) || ((At & EFI_PAGE_MASK) != 0)) {
        Print (L"usage: DwUfsHciTest <mmio base> [vs] [<list address>]\n");
        return EFI_INVALID_PARAMETER;
      }
    }
  }

  if (mBase == 0) {
    Print (L"usage: DwUfsHciTest <mmio base> [vs] [<list address>]\n");
    return EFI_INVALID_PARAMETER;
  }

  Print (L"UFSHCI at 0x%lx, CAP 0x%x, vendor attributes %a\n", (UINT64)mBase, HciRead (HCI_CAP),
    RestoreVendorAttrs ? "restored" : "left at reset values");
  DumpHci (L"before");
  DumpAttrs (L"before (firmware set-up)");

  Status = ResetAndLink (RestoreVendorAttrs);
  if (!EFI_ERROR (Status)) {
    Status = SendNopOut (At);
  }

  Print (L"Result: %r\n", Status);
  return Status;
}
