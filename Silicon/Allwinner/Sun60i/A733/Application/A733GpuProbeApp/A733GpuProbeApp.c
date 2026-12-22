/** @file
  A733 GPU (PowerVR BXM) bring-up probe, run by hand from the Shell.

  Usage: A733GpuProbeApp [status | ppu | gates | clocks |
                          domain <5|6> <on|off|dyn> | id [-force]]

  "id" is refused unless gates, clocks and both PCK domains read as on: a
  GPU register read while unpowered stalls the bus. Register layout from
  the Radxa BSP (ccu-sun60iw2.c, pck600_domains.c, rgx_sunxi).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/FdtProvider.h>
#include <Protocol/ShellParameters.h>

#define GPU_CORE_HZ  600000000

//
// CCU (offsets from the "allwinner,sun60iw2-ccu" reg).
//
#define CCU_PLL_GPU0         0x00E0
#define CCU_AHB_GATE         0x05C0
#define CCU_AHB_GATE_GPU0    BIT7
#define CCU_AHB_KEY          0x010000FF
#define CCU_MBUS_GATE        0x05E0
#define CCU_MBUS_GATE_GPU0   BIT16
#define CCU_MBUS_KEY         0x41055800
#define CCU_MBUS_ENABLE      0x05E4
#define CCU_GPU0_CLK         0x0B20
#define CCU_GPU0_CLK_GATE    BIT31
#define CCU_GPU0_BGR         0x0B24
#define CCU_GPU0_BGR_GATE    BIT0
#define CCU_GPU0_BGR_RESET   BIT16

//
// PCK-600 (offsets from the "allwinner,sun60iw2-pck" reg).
//
#define PCK_DOMAIN(n)        ((UINTN)(n) << 12)
#define PPU_PWPR             0x000
#define PPU_PWSR             0x008
#define PPU_MODE_MASK        0xF
#define PPU_MODE_ON          0x8
#define PCK_GPU_TOP          5
#define PCK_GPU_CORE         6

//
// GPU registers (Linux pvr_rogue_cr_defs.h, GPL-2.0-only OR MIT).
//
#define ROGUE_CR_CORE_ID_LEGACY  0x0018
#define ROGUE_CR_CORE_ID_PBVNC   0x0020

STATIC CONST CHAR8 *CONST  mCcuCompat[] = { "allwinner,sun60iw2-ccu", NULL };
STATIC CONST CHAR8 *CONST  mPckCompat[] = { "allwinner,sun60iw2-pck", NULL };
STATIC CONST CHAR8 *CONST  mPpuCompat[] = { "allwinner,sun60iw2-pck-600", NULL };
STATIC CONST CHAR8 *CONST  mGpuCompat[] = { "img,gpu", NULL };

typedef struct {
  CONST VOID  *Fdt;
  INT32       GpuNode;
  INT32       PpuNode;
  UINTN       Ccu;
  UINTN       Pck;
  UINTN       Gpu;
  UINT64      GpuSize;
} PROBE;

STATIC
EFI_STATUS
ProbeInit (
  OUT PROBE  *P
  )
{
  UINT64 Base;
  INT32  Node;

  P->Fdt = FdtHelperGetHobFdt ();
  if (P->Fdt == NULL) {
    Print (L"no device tree\n");
    return EFI_NOT_FOUND;
  }

  Node = FdtHelperFindCompatible (P->Fdt, -1, mCcuCompat, NULL);
  if ((Node < 0) || EFI_ERROR (FdtHelperGetReg (P->Fdt, Node, 0, &Base, NULL))) {
    Print (L"no CCU in the device tree\n");
    return EFI_NOT_FOUND;
  }
  P->Ccu = (UINTN)Base;

  Node = FdtHelperFindCompatible (P->Fdt, -1, mPckCompat, NULL);
  if ((Node < 0) || EFI_ERROR (FdtHelperGetReg (P->Fdt, Node, 0, &Base, NULL))) {
    Print (L"no PCK in the device tree\n");
    return EFI_NOT_FOUND;
  }
  P->Pck     = (UINTN)Base;
  P->PpuNode = FdtHelperFindCompatible (P->Fdt, -1, mPpuCompat, NULL);

  P->GpuNode = FdtHelperFindCompatible (P->Fdt, -1, mGpuCompat, NULL);
  if ((P->GpuNode < 0) || EFI_ERROR (FdtHelperGetReg (P->Fdt, P->GpuNode, 0, &Base, &P->GpuSize))) {
    Print (L"no GPU in the device tree\n");
    return EFI_NOT_FOUND;
  }
  P->Gpu = (UINTN)Base;
  return EFI_SUCCESS;
}

STATIC
UINT32
DomainStatus (
  IN CONST PROBE  *P,
  IN UINTN        Domain
  )
{
  return MmioRead32 (P->Pck + PCK_DOMAIN (Domain) + PPU_PWSR);
}

STATIC
BOOLEAN
DomainOn (
  IN CONST PROBE  *P,
  IN UINTN        Domain
  )
{
  return (DomainStatus (P, Domain) & PPU_MODE_MASK) == PPU_MODE_ON;
}

STATIC
VOID
CmdStatus (
  IN CONST PROBE  *P
  )
{
  UINT32 Ahb, Mbus, Clk, Bgr;
  UINT64 Rate;
  UINTN  Domain;

  Ahb  = MmioRead32 (P->Ccu + CCU_AHB_GATE);
  Mbus = MmioRead32 (P->Ccu + CCU_MBUS_GATE);
  Clk  = MmioRead32 (P->Ccu + CCU_GPU0_CLK);
  Bgr  = MmioRead32 (P->Ccu + CCU_GPU0_BGR);

  Print (L"GPU      0x%lx size 0x%lx (DT)\n", (UINT64)P->Gpu, P->GpuSize);
  Print (L"CCU      0x%lx\n", (UINT64)P->Ccu);
  Print (L"  PLL_GPU0  0x%03x = 0x%08x\n", CCU_PLL_GPU0, MmioRead32 (P->Ccu + CCU_PLL_GPU0));
  Print (L"  AHB gate  0x%03x = 0x%08x  gpu0 %a\n", CCU_AHB_GATE, Ahb, (Ahb & CCU_AHB_GATE_GPU0) ? "on" : "OFF");
  Print (L"  MBUS gate 0x%03x = 0x%08x  gpu0 %a\n", CCU_MBUS_GATE, Mbus, (Mbus & CCU_MBUS_GATE_GPU0) ? "on" : "OFF");
  Print (L"  MBUS en   0x%03x = 0x%08x\n", CCU_MBUS_ENABLE, MmioRead32 (P->Ccu + CCU_MBUS_ENABLE));
  Print (L"  GPU0 clk  0x%03x = 0x%08x  gate %a, mux %u, div field %u\n", CCU_GPU0_CLK, Clk,
    (Clk & CCU_GPU0_CLK_GATE) ? "on" : "OFF", (Clk >> 24) & 0x7, Clk & 0xF);
  Print (L"  GPU0 BGR  0x%03x = 0x%08x  bus gate %a, reset %a\n", CCU_GPU0_BGR, Bgr,
    (Bgr & CCU_GPU0_BGR_GATE) ? "on" : "OFF", (Bgr & CCU_GPU0_BGR_RESET) ? "deasserted" : "ASSERTED");
  if (!EFI_ERROR (FdtDeviceGetClockRate (P->Fdt, P->GpuNode, "clk", &Rate))) {
    Print (L"  clk rate  %lu Hz\n", Rate);
  }
  Print (L"PCK      0x%lx\n", (UINT64)P->Pck);
  for (Domain = PCK_GPU_TOP; Domain <= PCK_GPU_CORE; Domain++) {
    Print (L"  domain %u (%a)  PWPR 0x%08x  PWSR 0x%08x  %a\n", Domain,
      (Domain == PCK_GPU_TOP) ? "GPU_TOP" : "GPU_CORE",
      MmioRead32 (P->Pck + PCK_DOMAIN (Domain) + PPU_PWPR), DomainStatus (P, Domain),
      DomainOn (P, Domain) ? "on" : "OFF");
  }
}

//
// Arm CoreLink PCK-600 PPU registers (PPU TRM): read-only side by side for
// the two GPU domains, to see which input keeps GPU_CORE from reporting ON.
//
STATIC CONST struct {
  UINT32    Offset;
  CHAR16    *Name;
} mPpuRegs[] = {
  { 0x000, L"PWPR" }, { 0x004, L"PMER" }, { 0x008, L"PWSR" }, { 0x010, L"DISR" },
  { 0x014, L"MISR" }, { 0x018, L"STSR" }, { 0x01C, L"UNLK" }, { 0x020, L"PWCR" },
  { 0x024, L"PTCR" }, { 0x030, L"IMR"  }, { 0x034, L"AIMR" }, { 0x038, L"ISR"  },
  { 0x03C, L"AISR" }, { 0x040, L"IESR" }, { 0x044, L"OPSR" }, { 0x050, L"FUNRR" },
  { 0x054, L"FULRR" }, { 0x058, L"MEMRR" }, { 0x170, L"DCDR0" }, { 0x174, L"DCDR1" },
  { 0xFB0, L"IDR0" }, { 0xFB4, L"IDR1" }, { 0xFC8, L"IIDR" }, { 0xFCC, L"AIDR" },
};

STATIC
VOID
CmdPpu (
  IN CONST PROBE  *P
  )
{
  UINTN Index;

  Print (L"PPU reg       domain 5 (TOP)  domain 6 (CORE)\n");
  for (Index = 0; Index < ARRAY_SIZE (mPpuRegs); Index++) {
    Print (L"  %-5s 0x%03x  0x%08x      0x%08x\n", mPpuRegs[Index].Name, mPpuRegs[Index].Offset,
      MmioRead32 (P->Pck + PCK_DOMAIN (PCK_GPU_TOP) + mPpuRegs[Index].Offset),
      MmioRead32 (P->Pck + PCK_DOMAIN (PCK_GPU_CORE) + mPpuRegs[Index].Offset));
  }
}

STATIC
VOID
CmdGates (
  IN CONST PROBE  *P
  )
{
  MmioWrite32 (P->Ccu + CCU_AHB_GATE, MmioRead32 (P->Ccu + CCU_AHB_GATE) | CCU_AHB_GATE_GPU0 | CCU_AHB_KEY);
  MmioWrite32 (P->Ccu + CCU_MBUS_GATE, MmioRead32 (P->Ccu + CCU_MBUS_GATE) | CCU_MBUS_GATE_GPU0 | CCU_MBUS_KEY);
  Print (L"gates: AHB 0x%08x, MBUS 0x%08x\n", MmioRead32 (P->Ccu + CCU_AHB_GATE), MmioRead32 (P->Ccu + CCU_MBUS_GATE));
}

STATIC
VOID
CmdClocks (
  IN CONST PROBE  *P
  )
{
  EFI_STATUS Status;
  UINT64     Rate = 0;

  Status = FdtDeviceSetResets (P->Fdt, P->GpuNode, FALSE);
  Print (L"reset_bus deassert: %r\n", Status);
  if (!EFI_ERROR (Status)) {
    Status = FdtDeviceEnableClock (P->Fdt, P->GpuNode, "clk_bus", TRUE);
    Print (L"clk_bus on: %r\n", Status);
  }
  if (!EFI_ERROR (Status)) {
    Status = FdtDeviceSetClockRate (P->Fdt, P->GpuNode, "clk", GPU_CORE_HZ);
    Print (L"clk %u Hz: %r\n", GPU_CORE_HZ, Status);
  }
  if (!EFI_ERROR (Status)) {
    Status = FdtDeviceEnableClock (P->Fdt, P->GpuNode, "clk", TRUE);
    Print (L"clk on: %r\n", Status);
  }
  if (!EFI_ERROR (FdtDeviceGetClockRate (P->Fdt, P->GpuNode, "clk", &Rate))) {
    Print (L"clk rate now %lu Hz\n", Rate);
  }
}

STATIC
VOID
CmdDomain (
  IN CONST PROBE  *P,
  IN UINT32       Domain,
  IN BOOLEAN      On
  )
{
  FDT_POWER_DOMAIN_PROTOCOL *Pd;
  EFI_STATUS                Status;

  if ((Domain != PCK_GPU_TOP) && (Domain != PCK_GPU_CORE)) {
    Print (L"only domains %u and %u are GPU domains\n", PCK_GPU_TOP, PCK_GPU_CORE);
    return;
  }
  if (P->PpuNode < 0) {
    Print (L"no PCK-600 power-domain node\n");
    return;
  }
  Pd = FdtDeviceFindProvider (P->Fdt, &gFdtPowerDomainProtocolGuid, FdtDeviceGetPhandle (P->Fdt, P->PpuNode));
  if (Pd == NULL) {
    Print (L"PCK-600 provider (Sun60iPckDxe) not installed\n");
    return;
  }
  Status = Pd->Set (Pd, &Domain, 1, On);
  Print (L"domain %u %a: %r, PWSR 0x%08x\n", Domain, On ? "on" : "off", Status, DomainStatus (P, Domain));
}

//
// PWPR = PWR_DYN_EN (BIT8), policy OFF: the PPU follows the device's active
// signal (DISR) instead of a static ON request. Value and target taken from
// the Radxa BSP rgx_sunxi FPGA helper, which writes 0x100 to PCK + 0x6000
// (domain 6 PWPR). Undo with "domain <n> on" (static ON) or "off".
//
#define PPU_PWPR_DYN_EN  BIT8

STATIC
VOID
CmdDomainDyn (
  IN CONST PROBE  *P,
  IN UINT32       Domain
  )
{
  UINTN Base;

  if ((Domain != PCK_GPU_TOP) && (Domain != PCK_GPU_CORE)) {
    Print (L"only domains %u and %u are GPU domains\n", PCK_GPU_TOP, PCK_GPU_CORE);
    return;
  }
  Base = P->Pck + PCK_DOMAIN (Domain);
  Print (L"domain %u before: PWPR 0x%08x PWSR 0x%08x DISR 0x%08x MISR 0x%08x\n", Domain,
    MmioRead32 (Base + PPU_PWPR), MmioRead32 (Base + PPU_PWSR), MmioRead32 (Base + 0x010), MmioRead32 (Base + 0x014));
  MmioWrite32 (Base + PPU_PWPR, PPU_PWPR_DYN_EN);
  Print (L"domain %u after:  PWPR 0x%08x PWSR 0x%08x DISR 0x%08x MISR 0x%08x\n", Domain,
    MmioRead32 (Base + PPU_PWPR), MmioRead32 (Base + PPU_PWSR), MmioRead32 (Base + 0x010), MmioRead32 (Base + 0x014));
}

STATIC
VOID
CmdId (
  IN CONST PROBE  *P,
  IN BOOLEAN      Force
  )
{
  UINT32 Ahb, Mbus, Clk, Bgr;
  UINT64 CoreId, Legacy;

  Ahb  = MmioRead32 (P->Ccu + CCU_AHB_GATE) & CCU_AHB_GATE_GPU0;
  Mbus = MmioRead32 (P->Ccu + CCU_MBUS_GATE) & CCU_MBUS_GATE_GPU0;
  Clk  = MmioRead32 (P->Ccu + CCU_GPU0_CLK) & CCU_GPU0_CLK_GATE;
  Bgr  = MmioRead32 (P->Ccu + CCU_GPU0_BGR) & (CCU_GPU0_BGR_GATE | CCU_GPU0_BGR_RESET);
  if (!Force && ((Ahb == 0) || (Mbus == 0) || (Clk == 0) || (Bgr != (CCU_GPU0_BGR_GATE | CCU_GPU0_BGR_RESET)) ||
                 !DomainOn (P, PCK_GPU_TOP) || !DomainOn (P, PCK_GPU_CORE)))
  {
    Print (L"refused: GPU not fully powered (see status); a read now can stall the bus. Use -force to try anyway.\n");
    return;
  }
  if (P->GpuSize < ROGUE_CR_CORE_ID_PBVNC + 8) {
    Print (L"GPU window too small\n");
    return;
  }

  Print (L"reading CORE_ID at 0x%lx ...\n", (UINT64)(P->Gpu + ROGUE_CR_CORE_ID_PBVNC));
  CoreId = MmioRead64 (P->Gpu + ROGUE_CR_CORE_ID_PBVNC);
  Legacy = MmioRead64 (P->Gpu + ROGUE_CR_CORE_ID_LEGACY);
  Print (L"CR_CORE_ID 0x%016lx: BVNC %u.%u.%u.%u\n", CoreId, (UINT32)(CoreId >> 48) & 0xFFFF,
    (UINT32)(CoreId >> 32) & 0xFFFF, (UINT32)(CoreId >> 16) & 0xFFFF, (UINT32)CoreId & 0xFFFF);
  Print (L"CORE_ID (legacy) 0x%016lx\n", Legacy);
}

STATIC
VOID
Usage (
  VOID
  )
{
  Print (L"A733GpuProbeApp [status | ppu | gates | clocks | domain <5|6> <on|off|dyn> | id [-force]]\n");
}

EFI_STATUS
EFIAPI
A733GpuProbeAppEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_SHELL_PARAMETERS_PROTOCOL *Params;
  CHAR16                        **Argv = NULL;
  UINTN                         Argc   = 0;
  PROBE                         P;
  EFI_STATUS                    Status;

  if (!EFI_ERROR (gBS->HandleProtocol (ImageHandle, &gEfiShellParametersProtocolGuid, (VOID **)&Params))) {
    Argc = Params->Argc;
    Argv = Params->Argv;
  }

  Status = ProbeInit (&P);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((Argc < 2) || (StrCmp (Argv[1], L"status") == 0)) {
    CmdStatus (&P);
  } else if (StrCmp (Argv[1], L"ppu") == 0) {
    CmdPpu (&P);
  } else if (StrCmp (Argv[1], L"gates") == 0) {
    CmdGates (&P);
  } else if (StrCmp (Argv[1], L"clocks") == 0) {
    CmdClocks (&P);
  } else if ((StrCmp (Argv[1], L"domain") == 0) && (Argc == 4)) {
    if (StrCmp (Argv[3], L"on") == 0) {
      CmdDomain (&P, (UINT32)StrDecimalToUintn (Argv[2]), TRUE);
    } else if (StrCmp (Argv[3], L"dyn") == 0) {
      CmdDomainDyn (&P, (UINT32)StrDecimalToUintn (Argv[2]));
    } else if (StrCmp (Argv[3], L"off") == 0) {
      CmdDomain (&P, (UINT32)StrDecimalToUintn (Argv[2]), FALSE);
    } else {
      Usage ();
    }
  } else if (StrCmp (Argv[1], L"id") == 0) {
    CmdId (&P, (Argc > 2) && (StrCmp (Argv[2], L"-force") == 0));
  } else {
    Usage ();
    return EFI_INVALID_PARAMETER;
  }
  return EFI_SUCCESS;
}
