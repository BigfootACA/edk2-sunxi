/** @file
  PSCI probe, run by hand from the Shell.

  Usage: PsciProbeApp [list | features | on <mpidr|all> | scp]

  "on" starts a core on a stub that writes a mailbox and calls CPU_OFF.
  "scp" starts the SCP as SunxiScpDxe does at ExitBootServices; reset the
  board afterwards.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/ArmLib.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/ShellParameters.h>

#define PSCI_VERSION         0x84000000
#define PSCI_CPU_OFF         0x84000002
#define PSCI_CPU_ON64        0xC4000003
#define PSCI_AFFINITY_INFO64 0xC4000004
#define PSCI_FEATURES        0x8400000A
#define PSCI_CPU_SUSPEND32   0x84000001
#define PSCI_CPU_SUSPEND64   0xC4000001
#define PSCI_SYSTEM_SUSPEND32 0x8400000E
#define PSCI_SYSTEM_SUSPEND64 0xC400000E
#define PSCI_SET_SUSPEND_MODE 0x8400000F

#define MPIDR_AFF_MASK       0xFF00FFFFFFULL
#define MAX_CPUS             16
#define WAIT_US              100000

//
// Secondary entry (MMU and caches off, x0 = context_id = mailbox address):
//   mov x1, #1 ; str x1, [x0] ; dsb sy
//   movz w0, #0x0002 ; movk w0, #0x8400, lsl #16 ; smc #0   (CPU_OFF)
//   b .
//
STATIC CONST UINT32  mStub[] = {
  0xD2800021, 0xF9000001, 0xD5033F9F, 0x52800040, 0x72B08000, 0xD4000003, 0x14000000
};

STATIC CONST CHAR8 *CONST  mAffinity[] = { "ON", "OFF", "ON_PENDING" };

STATIC
INTN
Psci (
  IN UINTN  Function,
  IN UINTN  Arg1,
  IN UINTN  Arg2,
  IN UINTN  Arg3
  )
{
  ARM_SMC_ARGS Args = { 0 };

  Args.Arg0 = Function;
  Args.Arg1 = Arg1;
  Args.Arg2 = Arg2;
  Args.Arg3 = Arg3;
  ArmCallSmc (&Args);
  return (INTN)Args.Arg0;
}

STATIC
UINTN
ReadCpus (
  OUT UINT64  *Mpidr
  )
{
  CONST VOID   *Fdt;
  CONST UINT32 *Reg;
  CONST CHAR8  *Type;
  INT32        Cpus, Node, Cells, Len;
  UINTN        Count = 0;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return 0;
  }
  Cpus = FdtPathOffset (Fdt, "/cpus");
  if (Cpus < 0) {
    return 0;
  }
  Cells = FdtAddressCells (Fdt, Cpus);
  for (Node = FdtFirstSubnode (Fdt, Cpus); Node >= 0 && Count < MAX_CPUS; Node = FdtNextSubnode (Fdt, Node)) {
    Type = FdtGetProp (Fdt, Node, "device_type", NULL);
    Reg  = FdtGetProp (Fdt, Node, "reg", &Len);
    if ((Type == NULL) || (AsciiStrCmp (Type, "cpu") != 0) || (Reg == NULL) || (Len < Cells * 4)) {
      continue;
    }
    Mpidr[Count++] = (Cells == 2) ? (((UINT64)Fdt32ToCpu (Reg[0]) << 32) | Fdt32ToCpu (Reg[1])) : Fdt32ToCpu (Reg[0]);
  }
  return Count;
}

STATIC
VOID
CmdList (
  IN CONST UINT64  *Mpidr,
  IN UINTN         Count
  )
{
  INTN  Version, Info;
  UINTN Index;

  Version = Psci (PSCI_VERSION, 0, 0, 0);
  Print (L"PSCI %u.%u, CPU_ON64 features %d, this core MPIDR 0x%lx\n", (UINT32)(Version >> 16) & 0xFFFF,
    (UINT32)Version & 0xFFFF, Psci (PSCI_FEATURES, PSCI_CPU_ON64, 0, 0), ArmReadMpidr () & MPIDR_AFF_MASK);
  for (Index = 0; Index < Count; Index++) {
    Info = Psci (PSCI_AFFINITY_INFO64, Mpidr[Index], 0, 0);
    Print (L"  cpu%u MPIDR 0x%lx: AFFINITY_INFO %d (%a)\n", Index, Mpidr[Index], Info,
      ((Info >= 0) && (Info <= 2)) ? mAffinity[Info] : "error");
  }
}

STATIC
VOID
CpuOn (
  IN UINT64              Mpidr,
  IN EFI_PHYSICAL_ADDRESS  Page
  )
{
  volatile UINT64 *Mailbox;
  INTN            Status, Info;
  UINTN           Waited;

  Mailbox  = (volatile UINT64 *)(UINTN)(Page + 0x800);
  *Mailbox = 0;
  WriteBackInvalidateDataCacheRange ((VOID *)Mailbox, sizeof (UINT64));

  Status = Psci (PSCI_CPU_ON64, Mpidr, (UINTN)Page, (UINTN)Mailbox);
  for (Waited = 0; Status == 0 && Waited < WAIT_US; Waited += 100) {
    InvalidateDataCacheRange ((VOID *)Mailbox, sizeof (UINT64));
    if (*Mailbox == 1) {
      break;
    }
    MicroSecondDelay (100);
  }
  InvalidateDataCacheRange ((VOID *)Mailbox, sizeof (UINT64));
  Info = Psci (PSCI_AFFINITY_INFO64, Mpidr, 0, 0);
  Print (L"  MPIDR 0x%lx: CPU_ON %d, mailbox %lu after %u us, AFFINITY_INFO %d (%a)\n", Mpidr, Status,
    *Mailbox, (UINT32)Waited, Info, ((Info >= 0) && (Info <= 2)) ? mAffinity[Info] : "error");
}

STATIC
VOID
CmdFeatures (
  VOID
  )
{
  STATIC CONST struct {
    UINT32         Fid;
    CONST CHAR8    *Name;
  } Query[] = {
    { PSCI_CPU_SUSPEND32,    "CPU_SUSPEND (SMC32)"    },
    { PSCI_CPU_SUSPEND64,    "CPU_SUSPEND (SMC64)"    },
    { PSCI_SYSTEM_SUSPEND32, "SYSTEM_SUSPEND (SMC32)" },
    { PSCI_SYSTEM_SUSPEND64, "SYSTEM_SUSPEND (SMC64)" },
    { PSCI_SET_SUSPEND_MODE, "PSCI_SET_SUSPEND_MODE"  },
  };
  INTN  Version, Ret;
  UINTN Index;

  Version = Psci (PSCI_VERSION, 0, 0, 0);
  Print (L"PSCI_VERSION 0x%08x: %d (raw 0x%lx) = %u.%u\n", PSCI_VERSION, (INT32)Version, (UINT64)Version,
    (UINT32)(Version >> 16) & 0xFFFF, (UINT32)Version & 0xFFFF);
  for (Index = 0; Index < ARRAY_SIZE (Query); Index++) {
    Ret = Psci (PSCI_FEATURES, Query[Index].Fid, 0, 0);
    Print (L"PSCI_FEATURES(0x%08x %a): %d (raw 0x%lx)", Query[Index].Fid, Query[Index].Name, (INT32)Ret, (UINT64)Ret);
    if (((Query[Index].Fid == PSCI_CPU_SUSPEND32) || (Query[Index].Fid == PSCI_CPU_SUSPEND64)) && (Ret >= 0)) {
      Print (L" -> %a power_state format, OSI %a", (Ret & BIT1) ? "extended" : "original", (Ret & BIT0) ? "supported" : "not supported");
    }
    Print (L"\n");
  }
}

EFI_STATUS
EFIAPI
PsciProbeAppEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_SHELL_PARAMETERS_PROTOCOL *Params;
  CHAR16                        **Argv = NULL;
  UINTN                         Argc   = 0;
  UINT64                        Mpidr[MAX_CPUS];
  UINTN                         Count, Index;
  UINT64                        Self, Target;
  EFI_PHYSICAL_ADDRESS          Page = MAX_UINT32;
  EFI_STATUS                    Status;

  if (!EFI_ERROR (gBS->HandleProtocol (ImageHandle, &gEfiShellParametersProtocolGuid, (VOID **)&Params))) {
    Argc = Params->Argc;
    Argv = Params->Argv;
  }

  Count = ReadCpus (Mpidr);
  if ((Argc < 2) || (StrCmp (Argv[1], L"list") == 0)) {
    CmdList (Mpidr, Count);
    return EFI_SUCCESS;
  }
  if ((StrCmp (Argv[1], L"features") == 0) && (Argc == 2)) {
    CmdFeatures ();
    return EFI_SUCCESS;
  }
  if ((StrCmp (Argv[1], L"scp") == 0) && (Argc == 2)) {
    //
    // Allwinner only: what SunxiScpDxe does at ExitBootServices (SiP
    // ARM_SVC_ARISC_STARTUP with a below-4G device tree copy that stays
    // reserved), so CPU_ON can be compared before and after. BL31 must not
    // be asked twice: reset the board afterwards instead of booting an OS.
    //
    CONST VOID           *Fdt = FdtHelperGetHobFdt ();
    EFI_PHYSICAL_ADDRESS Copy = MAX_UINT32;
    ARM_SMC_ARGS         Args = { 0 };

    if ((Fdt == NULL) || (FdtCheckHeader (Fdt) != 0)) {
      Print (L"no device tree\n");
      return EFI_NOT_FOUND;
    }
    Status = gBS->AllocatePages (AllocateMaxAddress, EfiReservedMemoryType, EFI_SIZE_TO_PAGES (FdtTotalSize (Fdt)), &Copy);
    if (EFI_ERROR (Status)) {
      Print (L"AllocatePages: %r\n", Status);
      return Status;
    }
    CopyMem ((VOID *)(UINTN)Copy, Fdt, FdtTotalSize (Fdt));
    WriteBackDataCacheRange ((VOID *)(UINTN)Copy, FdtTotalSize (Fdt));
    Args.Arg0 = 0x8000FF10;
    Args.Arg1 = (UINTN)Copy;
    ArmCallSmc (&Args);
    Print (L"ARM_SVC_ARISC_STARTUP (tree at 0x%lx): 0x%lx\n", Copy, (UINT64)Args.Arg0);
    CmdList (Mpidr, Count);
    return EFI_SUCCESS;
  }
  if ((StrCmp (Argv[1], L"on") != 0) || (Argc != 3)) {
    Print (L"PsciProbeApp [list | features | on <mpidr|all> | scp]\n");
    return EFI_INVALID_PARAMETER;
  }

  //
  // Below 4 GiB, code type: the core starts with the MMU off, so the stub
  // must be in memory (cleaned to PoC), not only in this core's caches.
  //
  Status = gBS->AllocatePages (AllocateMaxAddress, EfiBootServicesCode, 1, &Page);
  if (EFI_ERROR (Status)) {
    Print (L"AllocatePages: %r\n", Status);
    return Status;
  }
  CopyMem ((VOID *)(UINTN)Page, mStub, sizeof (mStub));
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)Page, EFI_PAGE_SIZE);
  InvalidateInstructionCacheRange ((VOID *)(UINTN)Page, sizeof (mStub));
  Print (L"entry stub at 0x%lx\n", Page);

  Self = ArmReadMpidr () & MPIDR_AFF_MASK;
  if (StrCmp (Argv[2], L"all") == 0) {
    for (Index = 0; Index < Count; Index++) {
      if (Mpidr[Index] != Self) {
        CpuOn (Mpidr[Index], Page);
      }
    }
  } else {
    Target = StrHexToUint64 (Argv[2]);
    CpuOn (Target, Page);
  }

  //
  // A core still running the stub would execute freed memory; keep the page
  // unless every target reported OFF again. Leaking one page is harmless.
  //
  return EFI_SUCCESS;
}
