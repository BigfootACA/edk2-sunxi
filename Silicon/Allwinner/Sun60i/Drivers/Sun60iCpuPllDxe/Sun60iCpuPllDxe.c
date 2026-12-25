/** @file
  sun60i CPU PLLs: resolves the cpu-l / cpu-b / dsu domains, voltage bin
  and OPPs of the running chip, prepares the PLLs for in-place retuning
  (BSP probe order: patterns, LFM, lock) and publishes
  CPU_PERF_HANDOFF_PROTOCOL.

  Fixed-voltage DFS only: each rail is held at the highest voltage its
  domains need in this bin; every PLL is retuned to its top OPP and back
  to measure the worst write-to-lock time.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/CpuPerfHandoff.h>

#define CPUPLL_DOMAINS  3             // cpu-l, cpu-b, dsu = clock IDs 1..3

//
// Per PLL, at clock ID * 0x1000.
//
#define CPUPLL_STRIDE        0x1000
#define CPUPLL_CTRL          0x00
#define   PLL_EN             BIT31
#define   PLL_LDO_EN         BIT30
#define   PLL_LOCK_EN        BIT29
#define   PLL_LOCK           BIT28
#define   PLL_OUTPUT         BIT27
#define   PLL_UPDATE         BIT26      // self-clearing
#define   PLL_N_SHIFT        8
#define   PLL_N_MASK         (0xFFU << PLL_N_SHIFT)
#define CPUPLL_PAT0          0x04
#define   PAT0_TRIANGULAR    (BIT29 | BIT30)
#define CPUPLL_PAT1          0x08
#define   PAT1_LFM_EN        BIT31
#define CPUPLL_LFM           0x18
#define   LFM_1125KHZ_PER_US (BIT31 | BIT8)
#define CPUPLL_CLUSTER       0x1C
#define   CLUSTER_MUX(r)     (((r) >> 24) & 0x7)
#define   CLUSTER_MUX_PLL    3
#define   CLUSTER_P(r)       (((r) >> 16) & 0x3)
#define CPUPLL_SIZE          (CPUPLL_DOMAINS * CPUPLL_STRIDE + CPUPLL_CLUSTER + 4)

#define PLL_N_MIN_VCO_HZ     672000000U   // BSP: N range at the reference
#define PLL_UPDATE_US        10000
#define PLL_LOCK_US          70000

//
// RTC CCU XO_CTRL: strap-selected DCXO frequency. Only the value measured
// on hardware is trusted (A7Z: 2 = 26 MHz).
//
#define RTC_XO_CTRL          0x160
#define   XO_FREQ(r)         (((r) >> 14) & 0x3)
#define   XO_FREQ_26M        2

STATIC CONST CHAR8 *CONST  mCompatibles[] = { "allwinner,sun60iw2-cpupll", NULL };
STATIC CONST CHAR8 *CONST  mDomainNames[CPUPLL_DOMAINS] = { "cpu-l", "cpu-b", "dsu" };

typedef struct {
  INT32                     Table;      // operating-points-v2
  INT32                     Node;       // first consumer
  INT32                     Regulator;  // its supply's node
  FDT_REGULATOR_PROTOCOL    *Supply;
  UINT32                    RampUvPerUs;
} CPUPLL_DOMAIN;

STATIC struct {
  CONST VOID                   *Fdt;
  INT32                        Node;
  UINT32                       FdtStructSize;
  UINTN                        Base;
  CPUPLL_DOMAIN                Domains[CPUPLL_DOMAINS];
  EFI_EVENT                    Event;
  EFI_EVENT                    OverlayEvent;
  BOOLEAN                      Done;
  BOOLEAN                      Parsed;
  CPU_PERF_HANDOFF_PROTOCOL    Handoff;
} mPll;

STATIC
UINTN
PllReg (
  IN UINTN  Domain,
  IN UINTN  Offset
  )
{
  return mPll.Base + (Domain + 1) * CPUPLL_STRIDE + Offset;
}

STATIC
BOOLEAN
GetU32 (
  IN  INT32        Node,
  IN  CONST CHAR8  *Name,
  OUT UINT32       *Value
  )
{
  CONST UINT32  *Prop;
  INT32         Length;

  Prop = FdtGetProp (mPll.Fdt, Node, Name, &Length);
  if ((Prop == NULL) || (Length != sizeof (UINT32))) {
    return FALSE;
  }

  *Value = Fdt32ToCpu (*Prop);
  return TRUE;
}

STATIC
INT32
NodeByPhandleProp (
  IN INT32        Node,
  IN CONST CHAR8  *Name
  )
{
  CONST UINT32  *Prop;
  INT32         Length;

  Prop = FdtGetProp (mPll.Fdt, Node, Name, &Length);
  if ((Prop == NULL) || (Length < (INT32)sizeof (UINT32))) {
    return -1;
  }

  return FdtNodeOffsetByPhandle (mPll.Fdt, Fdt32ToCpu (*Prop));
}

//
// Busy wait (firmware context, bounded) until (Read & Mask) == Value.
//
STATIC
BOOLEAN
WaitBits (
  IN UINTN   Reg,
  IN UINT32  Mask,
  IN UINT32  Value,
  IN UINTN   TimeoutUs
  )
{
  for ( ; TimeoutUs > 0; TimeoutUs--) {
    if ((MmioRead32 (Reg) & Mask) == Value) {
      return TRUE;
    }

    MicroSecondDelay (1);
  }

  return (MmioRead32 (Reg) & Mask) == Value;
}

//
// Wait for lock the BSP way: lock seen on three reads 3 us apart, then
// 20 us.
//
STATIC
BOOLEAN
PllLocked (
  IN UINTN  Domain
  )
{
  UINTN  Ctrl;
  UINTN  Us;
  UINTN  Seen;

  Ctrl = PllReg (Domain, CPUPLL_CTRL);
  for (Us = 0, Seen = 0; (Us < PLL_LOCK_US) && (Seen < 3); Us += 3) {
    Seen = ((MmioRead32 (Ctrl) & PLL_LOCK) != 0) ? Seen + 1 : 0;
    MicroSecondDelay (3);
  }

  if (Seen < 3) {
    return FALSE;
  }

  MicroSecondDelay (20);
  return TRUE;
}

//
// Retune to N in place. The N field reads back the applied N, not a
// pending one, and a write of N alone only arms the update bit: N and the
// update bit go in one write, or a read-modify-write of the update bit
// puts the old N back (A7Z: measured, 2026-12-07).
//
STATIC
BOOLEAN
PllSetN (
  IN UINTN   Domain,
  IN UINT32  N
  )
{
  UINTN  Ctrl;

  Ctrl = PllReg (Domain, CPUPLL_CTRL);
  MmioWrite32 (Ctrl, (MmioRead32 (Ctrl) & ~(PLL_N_MASK | PLL_UPDATE)) | (N << PLL_N_SHIFT) | PLL_UPDATE);
  if (!WaitBits (Ctrl, PLL_UPDATE, 0, PLL_UPDATE_US)) {
    return FALSE;
  }

  return PllLocked (Domain);
}

//
// The domain's effective clock in kHz, 0 unless it runs from its own
// enabled, locked PLL.
//
STATIC
UINT32
PllKhz (
  IN UINTN  Domain
  )
{
  UINT32  Ctrl;
  UINT32  Cluster;

  Ctrl    = MmioRead32 (PllReg (Domain, CPUPLL_CTRL));
  Cluster = MmioRead32 (PllReg (Domain, CPUPLL_CLUSTER));
  if (((Ctrl & (PLL_EN | PLL_LOCK)) != (PLL_EN | PLL_LOCK)) || (CLUSTER_MUX (Cluster) != CLUSTER_MUX_PLL)) {
    return 0;
  }

  return (mPll.Handoff.ReferenceHz / 1000) * ((Ctrl & PLL_N_MASK) >> PLL_N_SHIFT) >> CLUSTER_P (Cluster);
}

//
// "vfXXXX" / "26m-vfXXXX": the opp-microvolt-<bin> suffix of this chip.
//
STATIC
BOOLEAN
ResolveBin (
  VOID
  )
{
  CONST CHAR8 *CONST  SidCompat[] = { "allwinner,sunxi-sid", NULL };
  CONST CHAR8 *CONST  Cells[]     = { "dvfs_bak", "dvfs_ori" };
  CONST UINT32        *Table;
  UINT64              Base;
  UINT64              Size;
  UINT32              Offset;
  UINT32              Mask;
  UINT32              Shift;
  UINT32              Raw;
  UINT32              Code;
  INT32               Sid;
  INT32               Cell;
  INT32               Length;
  INT32               Index;

  Sid = FdtHelperFindCompatible (mPll.Fdt, -1, SidCompat, NULL);
  if ((Sid < 0) || EFI_ERROR (FdtHelperGetReg (mPll.Fdt, Sid, 0, &Base, &Size))) {
    return FALSE;
  }

  //
  // dvfs_bak overrides dvfs_ori when it is programmed (BSP).
  //
  Raw = 0;
  for (Index = 0; (Index < (INT32)ARRAY_SIZE (Cells)) && (Raw == 0); Index++) {
    Cell = FdtSubnodeOffset (mPll.Fdt, Sid, Cells[Index]);
    if ((Cell < 0) || !GetU32 (Cell, "offset", &Offset) || !GetU32 (Cell, "mask", &Mask) ||
        !GetU32 (Cell, "shift", &Shift) || (Offset + 4 > Size) || ((Offset & 3) != 0) || (Shift > 31))
    {
      continue;
    }

    Raw = (MmioRead32 ((UINTN)Base + Offset) >> Shift) & Mask;
    DEBUG ((DEBUG_INFO, "%a: SID %a = 0x%x (word 0x%x = 0x%08x)\n", __func__, Cells[Index], Raw, Offset, MmioRead32 ((UINTN)Base + Offset)));
  }

  //
  // An unlisted value keeps vf0000, as the BSP does.
  //
  Code  = 0;
  Table = FdtGetProp (mPll.Fdt, FdtPathOffset (mPll.Fdt, "/vf_mapping_table"), "table", &Length);
  if (Table == NULL) {
    return FALSE;
  }

  for (Index = 0; (Index + 2) * (INT32)sizeof (UINT32) <= Length; Index += 2) {
    if (Fdt32ToCpu (Table[Index]) == Raw) {
      Code = Fdt32ToCpu (Table[Index + 1]);
      break;
    }
  }

  AsciiSPrint (
    mPll.Handoff.VfBin,
    sizeof (mPll.Handoff.VfBin),
    "%avf%04x",
    (mPll.Handoff.ReferenceHz == 26000000) ? "26m-" : "",
    Code
    );
  return TRUE;
}

//
// Record Node as a consumer of domain Id - 1 (clocks = <&cpupll Id>).
//
STATIC
INT32
AddConsumer (
  IN INT32        Node,
  IN CONST CHAR8  *SupplyProperty
  )
{
  CONST UINT32   *Clock;
  CPUPLL_DOMAIN  *Domain;
  INT32          Length;
  INT32          Table;
  INT32          Supply;
  UINT32         Id;

  Clock = FdtGetProp (mPll.Fdt, Node, "clocks", &Length);
  if ((Clock == NULL) || (Length != 2 * sizeof (UINT32)) ||
      (FdtNodeOffsetByPhandle (mPll.Fdt, Fdt32ToCpu (Clock[0])) != mPll.Node))
  {
    return -1;
  }

  Id    = Fdt32ToCpu (Clock[1]);
  Table = NodeByPhandleProp (Node, "operating-points-v2");
  if ((Id < 1) || (Id > CPUPLL_DOMAINS) || (Table < 0)) {
    return -1;
  }

  //
  // Only one CPU per cluster carries cpu-supply (cpufreq-dt policy CPU);
  // the others must not name a different one. The supply's consumer node
  // is the one FdtDeviceGetSupply is asked about.
  //
  Supply = NodeByPhandleProp (Node, SupplyProperty);
  Domain = &mPll.Domains[Id - 1];
  if (Domain->Table < 0) {
    Domain->Table = Table;
  } else if ((Domain->Table != Table) || ((Supply >= 0) && (Domain->Regulator >= 0) && (Supply != Domain->Regulator))) {
    DEBUG ((DEBUG_ERROR, "%a: %a differs from its domain's OPP table or supply\n", __func__, FdtGetName ((VOID *)mPll.Fdt, Node, NULL)));
    return -1;
  }

  if ((Supply >= 0) && (Domain->Regulator < 0)) {
    Domain->Node      = Node;
    Domain->Regulator = Supply;
  }

  return (INT32)Id - 1;
}

STATIC
BOOLEAN
ReadOpps (
  IN UINTN  Index
  )
{
  CPU_PERF_DOMAIN  *Domain;
  CONST UINT32     *Hz;
  CONST UINT32     *Volt;
  CHAR8            Property[48];
  UINT64           Rate;
  UINT32           Khz;
  INT32            Opp;
  INT32            Length;
  UINTN            Slot;

  Domain = &mPll.Handoff.Domains[Index];
  AsciiSPrint (Property, sizeof (Property), "opp-microvolt-%a", mPll.Handoff.VfBin);
  for (Opp = FdtFirstSubnode (mPll.Fdt, mPll.Domains[Index].Table); Opp >= 0; Opp = FdtNextSubnode (mPll.Fdt, Opp)) {
    Hz   = FdtGetProp (mPll.Fdt, Opp, "opp-hz", &Length);
    Volt = (Length == 2 * sizeof (UINT32)) ? FdtGetProp (mPll.Fdt, Opp, Property, &Length) : NULL;
    if ((Hz == NULL) || (Volt == NULL) || (Length < (INT32)sizeof (UINT32)) || (Fdt32ToCpu (Volt[0]) == 0)) {
      continue;
    }

    Rate = LShiftU64 (Fdt32ToCpu (Hz[0]), 32) | Fdt32ToCpu (Hz[1]);
    if ((Domain->OppCount == CPU_PERF_MAX_OPPS) || (Rate % 1000 != 0) || (Rate / 1000 > MAX_UINT32)) {
      return FALSE;
    }

    //
    // The vendor tables are not in frequency order (dsu-opp-table lists
    // 1248 MHz second): insert sorted; a repeated frequency is an error.
    //
    Khz = (UINT32)(Rate / 1000);
    for (Slot = Domain->OppCount; (Slot > 0) && (Domain->Khz[Slot - 1] > Khz); Slot--) {
      Domain->Khz[Slot]        = Domain->Khz[Slot - 1];
      Domain->Microvolts[Slot] = Domain->Microvolts[Slot - 1];
    }

    if ((Slot > 0) && (Domain->Khz[Slot - 1] == Khz)) {
      return FALSE;
    }

    Domain->Khz[Slot]        = Khz;
    Domain->Microvolts[Slot] = Fdt32ToCpu (Volt[0]);
    Domain->OppCount++;
  }

  return Domain->OppCount != 0;
}

//
// The tree part: domains, their CPUs, supplies and OPP tables.
//
STATIC
BOOLEAN
ParseTree (
  VOID
  )
{
  CPU_PERF_DOMAIN  *Domain;
  CONST CHAR8      *Type;
  INT32            Cpus;
  INT32            Node;
  INT32            Index;
  UINTN            Id;

  for (Id = 0; Id < CPUPLL_DOMAINS; Id++) {
    mPll.Domains[Id].Node      = -1;
    mPll.Domains[Id].Table     = -1;
    mPll.Domains[Id].Regulator = -1;
    mPll.Handoff.Domains[Id].Name = mDomainNames[Id];
  }

  Cpus = FdtPathOffset (mPll.Fdt, "/cpus");
  for (Node = FdtFirstSubnode (mPll.Fdt, Cpus); (Cpus >= 0) && (Node >= 0); Node = FdtNextSubnode (mPll.Fdt, Node)) {
    Type = FdtGetProp (mPll.Fdt, Node, "device_type", NULL);
    if ((Type == NULL) || (AsciiStrCmp (Type, "cpu") != 0) || !FdtHelperIsAvailable (mPll.Fdt, Node)) {
      continue;
    }

    Index = AddConsumer (Node, "cpu-supply");
    if ((Index < 0) || (Index == CPUPLL_DOMAINS - 1) || (mPll.Handoff.Domains[Index].CpuCount == CPU_PERF_MAX_CPUS)) {
      DEBUG ((DEBUG_ERROR, "%a: CPU %a has no CPU PLL domain\n", __func__, FdtGetName ((VOID *)mPll.Fdt, Node, NULL)));
      return FALSE;
    }

    Domain = &mPll.Handoff.Domains[Index];
    Domain->CpuNodes[Domain->CpuCount++] = Node;
  }

  Node = FdtNodeOffsetByCompatible (mPll.Fdt, -1, "allwinner,dsufreq");
  if ((Node < 0) || (AddConsumer (Node, "dsu-supply") != CPUPLL_DOMAINS - 1)) {
    DEBUG ((DEBUG_ERROR, "%a: no DSU on the CPU PLLs\n", __func__));
    return FALSE;
  }

  if (!ResolveBin ()) {
    DEBUG ((DEBUG_ERROR, "%a: no SID voltage bin\n", __func__));
    return FALSE;
  }

  for (Id = 0; Id < CPUPLL_DOMAINS; Id++) {
    Domain = &mPll.Handoff.Domains[Id];
    Domain->Rail = (mPll.Domains[Id].Regulator >= 0) ?
                   FdtGetProp (mPll.Fdt, mPll.Domains[Id].Regulator, "regulator-name", NULL) : NULL;
    if ((mPll.Domains[Id].Node < 0) || (Domain->Rail == NULL) || ((Id < CPUPLL_DOMAINS - 1) && (Domain->CpuCount == 0)) ||
        !ReadOpps (Id))
    {
      DEBUG ((DEBUG_ERROR, "%a: domain %a incomplete for %a\n", __func__, mDomainNames[Id], mPll.Handoff.VfBin));
      return FALSE;
    }

    if (!GetU32 (mPll.Domains[Id].Regulator, "regulator-ramp-delay", &mPll.Domains[Id].RampUvPerUs)) {
      mPll.Domains[Id].RampUvPerUs = 0;
    }
  }

  mPll.Handoff.DomainCount = CPUPLL_DOMAINS;
  return TRUE;
}

//
// The PLL reference: the "dcxo" clock, cross-checked against the RTC CCU
// strap readout it comes from.
//
STATIC
EFI_STATUS
ResolveReference (
  VOID
  )
{
  EFI_STATUS  Status;
  UINT64      Rate;
  UINT64      RtcBase;
  UINT32      XoCtrl;
  INT32       Rtc;

  Status = FdtDeviceGetClockRate (mPll.Fdt, mPll.Node, "dcxo", &Rate);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Rtc = NodeByPhandleProp (mPll.Node, "clocks");
  if ((Rtc < 0) || EFI_ERROR (FdtHelperGetReg (mPll.Fdt, Rtc, 0, &RtcBase, NULL))) {
    return EFI_NOT_FOUND;
  }

  XoCtrl = MmioRead32 ((UINTN)RtcBase + RTC_XO_CTRL);
  DEBUG ((DEBUG_INFO, "%a: dcxo %lu Hz, XO_CTRL 0x%08x (frequency select %u)\n", __func__, Rate, XoCtrl, XO_FREQ (XoCtrl)));
  if ((Rate != 26000000) || (XO_FREQ (XoCtrl) != XO_FREQ_26M)) {
    DEBUG ((DEBUG_ERROR, "%a: reference not verified (only 26 MHz / select 2 is known)\n", __func__));
    return EFI_UNSUPPORTED;
  }

  mPll.Handoff.ReferenceHz = (UINT32)Rate;
  return EFI_SUCCESS;
}

//
// BSP probe init on a PLL that already clocks its domain.
//
STATIC
VOID
PreparePll (
  IN UINTN  Domain
  )
{
  BOOLEAN  Locked;

  if (PllKhz (Domain) == 0) {
    DEBUG ((DEBUG_WARN, "%a: %a not on a locked PLL; left alone\n", __func__, mDomainNames[Domain]));
    return;
  }

  MmioOr32 (PllReg (Domain, CPUPLL_PAT0), PAT0_TRIANGULAR);
  MmioOr32 (PllReg (Domain, CPUPLL_PAT1), PAT1_LFM_EN);
  MmioWrite32 (PllReg (Domain, CPUPLL_LFM), (MmioRead32 (PllReg (Domain, CPUPLL_LFM)) & ~BIT0) | LFM_1125KHZ_PER_US);
  Locked = PllSetN (Domain, (MmioRead32 (PllReg (Domain, CPUPLL_CTRL)) & PLL_N_MASK) >> PLL_N_SHIFT);
  DEBUG ((
    DEBUG_INFO,
    "%a: %a PAT0 0x%08x PAT1 0x%08x LFM 0x%08x, update + lock %a\n",
    __func__,
    mDomainNames[Domain],
    MmioRead32 (PllReg (Domain, CPUPLL_PAT0)),
    MmioRead32 (PllReg (Domain, CPUPLL_PAT1)),
    MmioRead32 (PllReg (Domain, CPUPLL_LFM)),
    Locked ? "ok" : "FAILED"
    ));
}

STATIC
EFI_STATUS
EFIAPI
Sample (
  IN CPU_PERF_HANDOFF_PROTOCOL  *This
  )
{
  UINTN  Index;

  for (Index = 0; Index < CPUPLL_DOMAINS; Index++) {
    This->Domains[Index].ActualKhz = PllKhz (Index);
    if (EFI_ERROR (mPll.Domains[Index].Supply->GetVoltage (mPll.Domains[Index].Supply, &This->Domains[Index].RailMicrovolts))) {
      This->Domains[Index].RailMicrovolts = 0;
    }
  }

  return EFI_SUCCESS;
}

//
// Hold every rail at the highest voltage its domains need in this bin.
//
STATIC
VOID
FixRails (
  VOID
  )
{
  CPU_PERF_DOMAIN  *Domain;
  UINT32           Target;
  UINT32           Now;
  UINT32           After;
  UINTN            Index;
  UINTN            Other;
  UINTN            Opp;
  EFI_STATUS       Status;

  for (Index = 0; Index < CPUPLL_DOMAINS; Index++) {
    if ((mPll.Handoff.Domains[Index].FixedRailMicrovolts != 0) || (mPll.Domains[Index].RampUvPerUs == 0)) {
      continue;
    }

    Target = 0;
    for (Other = Index; Other < CPUPLL_DOMAINS; Other++) {
      if (mPll.Domains[Other].Supply == mPll.Domains[Index].Supply) {
        Domain = &mPll.Handoff.Domains[Other];
        for (Opp = 0; Opp < Domain->OppCount; Opp++) {
          Target = MAX (Target, Domain->Microvolts[Opp]);
        }
      }
    }

    Status = mPll.Domains[Index].Supply->GetVoltage (mPll.Domains[Index].Supply, &Now);
    if (!EFI_ERROR (Status)) {
      Status = mPll.Domains[Index].Supply->SetVoltage (mPll.Domains[Index].Supply, Target);
    }

    if (!EFI_ERROR (Status)) {
      // Selector readback says nothing about settling: wait the ramp out.
      MicroSecondDelay ((MAX (Target, Now) - MIN (Target, Now)) / mPll.Domains[Index].RampUvPerUs + 50);
      Status = mPll.Domains[Index].Supply->GetVoltage (mPll.Domains[Index].Supply, &After);
    }

    DEBUG ((
      DEBUG_INFO,
      "%a: %a: %u -> %u uV, readback %u: %r\n",
      __func__,
      mPll.Handoff.Domains[Index].Rail,
      Now,
      Target,
      EFI_ERROR (Status) ? 0 : After,
      Status
      ));
    if (EFI_ERROR (Status) || (After != Target)) {
      continue;
    }

    for (Other = Index; Other < CPUPLL_DOMAINS; Other++) {
      if (mPll.Domains[Other].Supply == mPll.Domains[Index].Supply) {
        mPll.Handoff.Domains[Other].FixedRailMicrovolts = Target;
      }
    }
  }
}

//
// Cycle counter of the CPU running this code (PMU PMCCNTR_EL0), counting
// at EL2 too (PMCCFILTR_EL0.NSH); only for the measurement below.
//
STATIC
VOID
CyclesEnable (
  IN BOOLEAN  Enable
  )
{
  UINT64  Pmcr;

  __asm__ volatile ("mrs %0, pmcr_el0" : "=r" (Pmcr));
  if (Enable) {
    __asm__ volatile ("msr pmccfiltr_el0, %0" : : "r" ((UINT64)BIT27));
    __asm__ volatile ("msr pmcr_el0, %0" : : "r" (Pmcr | BIT6 | BIT0));   // LC, E
    __asm__ volatile ("msr pmcntenset_el0, %0" : : "r" ((UINT64)BIT31));
  } else {
    __asm__ volatile ("msr pmcntenclr_el0, %0" : : "r" ((UINT64)BIT31));
  }

  __asm__ volatile ("isb");
}

STATIC
UINT64
Cycles (
  VOID
  )
{
  UINT64  Value;

  __asm__ volatile ("isb; mrs %0, pmccntr_el0" : "=r" (Value));
  return Value;
}

//
// Effective clock of this CPU over about 20 us, in kHz.
//
STATIC
UINT32
EffectiveKhz (
  VOID
  )
{
  UINT64  Start;
  UINT64  Ns;
  UINT64  C0;

  Start = GetPerformanceCounter ();
  C0    = Cycles ();
  do {
    Ns = GetTimeInNanoSecond (GetPerformanceCounter () - Start);
  } while (Ns < 20000);

  return (UINT32)DivU64x64Remainder (MultU64x32 (Cycles () - C0, 1000000), Ns, NULL);
}

//
// TRUE if this code runs on one of the domain's CPUs.
//
STATIC
BOOLEAN
RunsHere (
  IN CONST CPU_PERF_DOMAIN  *Domain
  )
{
  CONST UINT32  *Reg;
  UINT64        Mpidr;
  UINT64        Id;
  INT32         Length;
  UINTN         Cpu;

  __asm__ volatile ("mrs %0, mpidr_el1" : "=r" (Mpidr));
  Mpidr &= 0xFF00FFFFFFULL;
  for (Cpu = 0; Cpu < Domain->CpuCount; Cpu++) {
    Reg = FdtGetProp (mPll.Fdt, Domain->CpuNodes[Cpu], "reg", &Length);
    if ((Reg == NULL) || ((Length != 4) && (Length != 8))) {
      continue;
    }

    Id = (Length == 8) ? (LShiftU64 (Fdt32ToCpu (Reg[0]), 32) | Fdt32ToCpu (Reg[1])) : Fdt32ToCpu (Reg[0]);
    if (Id == Mpidr) {
      return TRUE;
    }
  }

  return FALSE;
}

//
// Retune a CPU PLL to N in place (P unchanged). *LockNs: write to lock
// (BSP criterion). *SettleNs, when this code runs in the domain: write to
// the first 20 us window within 1% of the target, measured with the cycle
// counter (the LFM slews after lock is reported); else 0. FALSE on a
// timeout.
//
STATIC
BOOLEAN
RetunePll (
  IN  UINTN    Domain,
  IN  UINT32   N,
  IN  BOOLEAN  Here,
  OUT UINT64   *LockNs,
  OUT UINT64   *SettleNs,
  OUT UINT32   *SettledKhz
  )
{
  UINT64  Start;
  UINT32  Target;
  UINT32  Khz;

  Target      = mPll.Handoff.ReferenceHz / 1000 * N;
  *LockNs     = 0;
  *SettleNs   = 0;
  *SettledKhz = 0;
  Start       = GetPerformanceCounter ();
  if (!PllSetN (Domain, N)) {
    return FALSE;
  }

  *LockNs = GetTimeInNanoSecond (GetPerformanceCounter () - Start);
  if (!Here) {
    return TRUE;
  }

  do {
    Khz = EffectiveKhz ();
    if ((Khz >= Target - Target / 100) && (Khz <= Target + Target / 100)) {
      *SettleNs   = GetTimeInNanoSecond (GetPerformanceCounter () - Start);
      *SettledKhz = Khz;
      return TRUE;
    }
  } while (GetTimeInNanoSecond (GetPerformanceCounter () - Start) < PLL_LOCK_US * 1000ULL);

  *SettledKhz = Khz;
  return FALSE;
}

//
// Full-range retune of each CPU PLL at the fixed rail: boot -> top OPP ->
// boot, P 0 throughout. The DSU PLL is not touched.
//
STATIC
VOID
MeasureTransitions (
  VOID
  )
{
  CPU_PERF_DOMAIN  *Domain;
  UINT32           BootN;
  UINT32           TopN;
  UINT32           TopKhz;
  UINT64           Lock[2];
  UINT64           Settle[2];
  UINT32           Khz[2];
  BOOLEAN          Ok[2];
  BOOLEAN          Here;
  UINTN            Index;

  CyclesEnable (TRUE);
  for (Index = 0; Index < CPUPLL_DOMAINS - 1; Index++) {
    Domain = &mPll.Handoff.Domains[Index];
    TopKhz = Domain->Khz[Domain->OppCount - 1];
    BootN  = (MmioRead32 (PllReg (Index, CPUPLL_CTRL)) & PLL_N_MASK) >> PLL_N_SHIFT;
    TopN   = (UINT32)((UINT64)TopKhz * 1000 / mPll.Handoff.ReferenceHz);
    if ((PllKhz (Index) == 0) || (CLUSTER_P (MmioRead32 (PllReg (Index, CPUPLL_CLUSTER))) != 0) ||
        ((UINT64)TopN * mPll.Handoff.ReferenceHz != (UINT64)TopKhz * 1000) || (TopN > 0xFF) ||
        ((UINT64)BootN * mPll.Handoff.ReferenceHz < PLL_N_MIN_VCO_HZ) ||
        (Domain->FixedRailMicrovolts < Domain->Microvolts[Domain->OppCount - 1]))
    {
      DEBUG ((DEBUG_WARN, "%a: %a: not measurable (N %u -> %u, rail %u uV)\n", __func__, Domain->Name, BootN, TopN, Domain->FixedRailMicrovolts));
      continue;
    }

    //
    // Effective clock measured only where this code runs; elsewhere the
    // lock time alone is known and nothing is recorded as the transition.
    //
    Here  = RunsHere (Domain);
    if (Here) {
      DEBUG ((DEBUG_INFO, "%a: %a: running here, effective %u kHz before\n", __func__, Domain->Name, EffectiveKhz ()));
    }

    Ok[0] = RetunePll (Index, TopN, Here, &Lock[0], &Settle[0], &Khz[0]);
    Ok[1] = RetunePll (Index, BootN, Here, &Lock[1], &Settle[1], &Khz[1]);
    DEBUG ((
      DEBUG_INFO,
      "%a: %a: N %u -> %u: %a lock %lu ns, settled %lu ns at %u kHz; N %u -> %u: %a lock %lu ns, settled %lu ns at %u kHz; regs %u kHz\n",
      __func__, Domain->Name,
      BootN, TopN, Ok[0] ? "ok" : "TIMEOUT", Lock[0], Settle[0], Khz[0],
      TopN, BootN, Ok[1] ? "ok" : "TIMEOUT", Lock[1], Settle[1], Khz[1],
      PllKhz (Index)
      ));
    if (Here && Ok[0] && Ok[1] && (MAX (Settle[0], Settle[1]) < MAX_UINT32)) {
      Domain->MaxTransitionNs = (UINT32)MAX (Settle[0], Settle[1]);
    }
  }

  CyclesEnable (FALSE);
}

STATIC
VOID
LogDomains (
  VOID
  )
{
  CPU_PERF_DOMAIN  *Domain;
  UINTN            Index;
  UINTN            Opp;

  for (Index = 0; Index < CPUPLL_DOMAINS; Index++) {
    Domain = &mPll.Handoff.Domains[Index];
    DEBUG ((
      DEBUG_INFO,
      "Sun60iCpuPll: %a (%u CPUs, %a): %u kHz, rail %u uV (fixed %u), transition %u ns; %a OPPs",
      Domain->Name,
      Domain->CpuCount,
      Domain->Rail,
      Domain->ActualKhz,
      Domain->RailMicrovolts,
      Domain->FixedRailMicrovolts,
      Domain->MaxTransitionNs,
      mPll.Handoff.VfBin
      ));
    for (Opp = 0; Opp < Domain->OppCount; Opp++) {
      DEBUG ((DEBUG_INFO, " %u/%u", Domain->Khz[Opp] / 1000, Domain->Microvolts[Opp] / 1000));
    }

    DEBUG ((DEBUG_INFO, " (MHz/mV)\n"));
  }
}

//
// Runs on every regulator provider install until all three supplies are
// there, then once.
//
STATIC
VOID
EFIAPI
OnRegulator (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_HANDLE  Handle;
  EFI_STATUS  Status;
  UINTN       Index;
  VOID        *Proto;

  if (mPll.Done) {
    return;
  }

  //
  // Wait for FdtOverlayDxe so our cached FDT offsets and Handoff string/node
  // references are resolved against the final post-overlay FDT.
  //
  if (EFI_ERROR (gBS->LocateProtocol (&gFdtOverlaysReadyProtocolGuid, NULL, &Proto))) {
    return;
  }

  //
  // Re-resolve FDT offsets if an in-place overlay modified the FDT struct block
  // since our last pass.
  //
  if (mPll.FdtStructSize != Fdt32ToCpu (((CONST FDT_HEADER *)mPll.Fdt)->SizeDtStruct)) {
    mPll.Node          = FdtHelperFindCompatible (mPll.Fdt, -1, mCompatibles, NULL);
    mPll.FdtStructSize = Fdt32ToCpu (((CONST FDT_HEADER *)mPll.Fdt)->SizeDtStruct);
    mPll.Parsed        = FALSE;
    if (mPll.Node < 0) {
      DEBUG ((DEBUG_WARN, "Sun60iCpuPll: cpupll node lost after FDT update\n"));
      mPll.Done = TRUE;
      if (mPll.Event != NULL) { gBS->CloseEvent (mPll.Event); mPll.Event = NULL; }
      if (mPll.OverlayEvent != NULL) { gBS->CloseEvent (mPll.OverlayEvent); mPll.OverlayEvent = NULL; }
      return;
    }
  }

  //
  // The reference clock (CCU provider) first: the bin name carries it.
  //
  if (!mPll.Parsed) {
    Status = ResolveReference ();
    if (Status == EFI_NOT_READY) {
      return;
    }

    if (EFI_ERROR (Status) || !ParseTree ()) {
      DEBUG ((DEBUG_WARN, "Sun60iCpuPll: no CPU performance handoff\n"));
      mPll.Done = TRUE;
      if (mPll.Event != NULL) { gBS->CloseEvent (mPll.Event); mPll.Event = NULL; }
      if (mPll.OverlayEvent != NULL) { gBS->CloseEvent (mPll.OverlayEvent); mPll.OverlayEvent = NULL; }
      return;
    }

    mPll.Parsed = TRUE;
  }

  for (Index = 0; Index < CPUPLL_DOMAINS; Index++) {
    if (EFI_ERROR (FdtDeviceGetSupply (
                     mPll.Fdt,
                     mPll.Domains[Index].Node,
                     (Index < CPUPLL_DOMAINS - 1) ? "cpu" : "dsu",
                     &mPll.Domains[Index].Supply
                     )))
    {
      return;
    }
  }

  mPll.Done = TRUE;
  if (mPll.Event != NULL) { gBS->CloseEvent (mPll.Event); mPll.Event = NULL; }
  if (mPll.OverlayEvent != NULL) { gBS->CloseEvent (mPll.OverlayEvent); mPll.OverlayEvent = NULL; }
  for (Index = 0; Index < CPUPLL_DOMAINS; Index++) {
    PreparePll (Index);
  }

  FixRails ();
  MeasureTransitions ();

  Sample (&mPll.Handoff);
  LogDomains ();

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (&Handle, &gCpuPerfHandoffProtocolGuid, &mPll.Handoff, NULL);
  ASSERT_EFI_ERROR (Status);
}

EFI_STATUS
EFIAPI
Sun60iCpuPllDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  UINT64  Base;
  UINT64  Size;
  VOID    *Registration;

  mPll.Fdt = FdtHelperGetHobFdt ();
  if (mPll.Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  mPll.Node = FdtHelperFindCompatible (mPll.Fdt, -1, mCompatibles, NULL);
  if ((mPll.Node < 0) || EFI_ERROR (FdtHelperGetReg (mPll.Fdt, mPll.Node, 0, &Base, &Size)) || (Size < CPUPLL_SIZE)) {
    return EFI_NOT_FOUND;
  }

  mPll.FdtStructSize = Fdt32ToCpu (((CONST FDT_HEADER *)mPll.Fdt)->SizeDtStruct);

  mPll.Base             = (UINTN)Base;
  mPll.Handoff.Revision = CPU_PERF_HANDOFF_REVISION;
  mPll.Handoff.Sample   = Sample;
  mPll.Event        = EfiCreateProtocolNotifyEvent (&gFdtRegulatorProtocolGuid, TPL_CALLBACK, OnRegulator, NULL, &Registration);
  mPll.OverlayEvent = EfiCreateProtocolNotifyEvent (&gFdtOverlaysReadyProtocolGuid, TPL_CALLBACK, OnRegulator, NULL, &Registration);
  return ((mPll.Event != NULL) && (mPll.OverlayEvent != NULL)) ? EFI_SUCCESS : EFI_OUT_OF_RESOURCES;
}
