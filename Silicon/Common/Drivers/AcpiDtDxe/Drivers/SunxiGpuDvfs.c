/** @file
  GPU DVFS data in the PEP0 _DSD: the "img,gpu" OPPs for this chip's
  voltage bin, the gpu-supply name, the PLL reference and the rail's boot
  voltage. sunxi_pep scales only when it also finds the rail's PMIC
  consumer row.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/PrintLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Protocol/CpuPerfHandoff.h>
#include <Protocol/FdtProvider.h>
#include "Sunxi.h"

#define GPU_DVFS_DATA_VERSION  1
#define GPU_DVFS_MAX_OPPS      16
#define GPU_DVFS_COMPATIBLE    "img,gpu"

typedef struct {
  UINT32         ReferenceHz;
  CONST CHAR8    *VfBin;
  CONST CHAR8    *Rail;
  UINT32         RailPhandle;
  UINT32         OppCount;
  UINT32         Khz[GPU_DVFS_MAX_OPPS];
  UINT32         Microvolts[GPU_DVFS_MAX_OPPS];
} GPU_DVFS_DATA;

STATIC
UINT32
GpuDvfsPhandle (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Name
  )
{
  CONST UINT32 *Prop;
  INT32 Length;

  Prop = FdtGetProp (Fdt, Node, Name, &Length);
  if ((Prop == NULL) || (Length < (INT32)sizeof (UINT32))) return 0;
  return Fdt32ToCpu (*Prop);
}

//
// The GPU node's OPPs for the handoff's bin and its supply; FALSE (with a
// log line) when anything is missing or inconsistent.
//
STATIC
BOOLEAN
GpuDvfsRead (
  IN  CONST VOID     *Fdt,
  OUT GPU_DVFS_DATA  *Data
  )
{
  CPU_PERF_HANDOFF_PROTOCOL *Handoff;
  CONST UINT32 *Hz, *Volt;
  CHAR8 Property[48];
  UINT64 Rate;
  UINT32 Khz, Phandle;
  INT32 Gpu, Table, Rail, Opp, Length;
  UINTN Slot;

  ZeroMem (Data, sizeof (*Data));
  if (EFI_ERROR (gBS->LocateProtocol (&gCpuPerfHandoffProtocolGuid, NULL, (VOID **)&Handoff)) ||
      (Handoff->Revision != CPU_PERF_HANDOFF_REVISION) || (Handoff->VfBin[0] == '\0'))
  {
    DEBUG ((DEBUG_INFO, "%a: no verified bin; no GPU DVFS data\n", __func__));
    return FALSE;
  }

  Gpu = AcpiDtFindCompatible (Fdt, GPU_DVFS_COMPATIBLE);
  if (Gpu < 0) return FALSE;
  Phandle = GpuDvfsPhandle (Fdt, Gpu, "operating-points-v2");
  Table   = (Phandle != 0) ? FdtNodeOffsetByPhandle (Fdt, Phandle) : -1;
  Data->RailPhandle = GpuDvfsPhandle (Fdt, Gpu, "gpu-supply");
  Rail    = (Data->RailPhandle != 0) ? FdtNodeOffsetByPhandle (Fdt, Data->RailPhandle) : -1;
  if ((Table < 0) || (Rail < 0)) {
    DEBUG ((DEBUG_WARN, "%a: GPU node without OPP table or gpu-supply; no GPU DVFS data\n", __func__));
    return FALSE;
  }
  Data->Rail = FdtGetProp (Fdt, Rail, "regulator-name", NULL);
  if ((Data->Rail == NULL) || (Data->Rail[0] == '\0')) return FALSE;

  //
  // The CPU bin key carries a "26m-" prefix on a 26 MHz reference (the CPU
  // OPP rates differ there); the GPU table has only the plain vfXXXX keys,
  // its rates come from fixed PERI0 outputs and its own PLL. Use the full
  // key if the table has it, else the key without that prefix.
  //
  Data->VfBin = Handoff->VfBin;
  for (Opp = FdtFirstSubnode (Fdt, Table); Opp >= 0; Opp = FdtNextSubnode (Fdt, Opp)) {
    AsciiSPrint (Property, sizeof (Property), "opp-microvolt-%a", Data->VfBin);
    if (FdtGetProp (Fdt, Opp, Property, NULL) != NULL) break;
  }
  if ((Opp < 0) && (AsciiStrnCmp (Handoff->VfBin, "26m-", 4) == 0)) {
    Data->VfBin = Handoff->VfBin + 4;
  }
  AsciiSPrint (Property, sizeof (Property), "opp-microvolt-%a", Data->VfBin);
  for (Opp = FdtFirstSubnode (Fdt, Table); Opp >= 0; Opp = FdtNextSubnode (Fdt, Opp)) {
    Hz   = FdtGetProp (Fdt, Opp, "opp-hz", &Length);
    Volt = (Length == 2 * sizeof (UINT32)) ? FdtGetProp (Fdt, Opp, Property, &Length) : NULL;
    if ((Hz == NULL) || (Volt == NULL) || (Length < (INT32)sizeof (UINT32)) || (Fdt32ToCpu (Volt[0]) == 0)) {
      continue;
    }

    Rate = LShiftU64 (Fdt32ToCpu (Hz[0]), 32) | Fdt32ToCpu (Hz[1]);
    if ((Data->OppCount == GPU_DVFS_MAX_OPPS) || (Rate % 1000 != 0) || (Rate / 1000 > MAX_UINT32) ||
        (Fdt32ToCpu (Volt[0]) % 10000 != 0))
    {
      DEBUG ((DEBUG_WARN, "%a: unusable OPP %a; no GPU DVFS data\n", __func__, FdtGetName ((VOID *)Fdt, Opp, NULL)));
      return FALSE;
    }

    Khz = (UINT32)(Rate / 1000);
    for (Slot = Data->OppCount; (Slot > 0) && (Data->Khz[Slot - 1] > Khz); Slot--) {
      Data->Khz[Slot]        = Data->Khz[Slot - 1];
      Data->Microvolts[Slot] = Data->Microvolts[Slot - 1];
    }
    if ((Slot > 0) && (Data->Khz[Slot - 1] == Khz)) return FALSE;
    Data->Khz[Slot]        = Khz;
    Data->Microvolts[Slot] = Fdt32ToCpu (Volt[0]);
    Data->OppCount++;
  }

  //
  // Voltage must not fall as frequency rises.
  //
  for (Slot = 1; Slot < Data->OppCount; Slot++) {
    if (Data->Microvolts[Slot] < Data->Microvolts[Slot - 1]) return FALSE;
  }

  return Data->OppCount != 0;
}

/**
  The regulator-name of the GPU supply when the tree gives complete GPU
  DVFS data, else NULL (for the PMIC consumer row).
**/
CONST CHAR8 *
SunxiGpuDvfsRail (
  IN CONST VOID  *Fdt
  )
{
  GPU_DVFS_DATA Data;

  return GpuDvfsRead (Fdt, &Data) ? Data.Rail : NULL;
}

/* The CCU provider resolves the actual PLL outputs. Publish all five in
 * hardware mux order, together with a verified low-voltage transition OPP. */
STATIC
VOID
GpuAddParents (
  IN OUT AML_BUFFER *Extra,
  IN OUT UINTN      *Count,
  IN GPU_DVFS_DATA *Data
  )
{
  CONST VOID *Live = FdtHelperGetHobFdt ();
  INT32 Gpu = AcpiDtFindCompatible (Live, GPU_DVFS_COMPATIBLE);
  UINT32 Rates[5];
  CHAR8 Name[16];
  UINT64 Rate, Transition;
  AML_BUFFER Parents;
  UINTN I;
  if (Gpu < 0) return;
  INT32 Table = FdtNodeOffsetByPhandle (Live, GpuDvfsPhandle (Live, Gpu, "operating-points-v2"));
  if ((Table < 0) || EFI_ERROR (AcpiDtGetInteger (Live, Table, "edk2,transition-parent", &Transition)) ||
      !Transition || (Transition > ARRAY_SIZE (Rates))) return;
  for (I = 0; I < ARRAY_SIZE (Rates); I++) {
    AsciiSPrint (Name, sizeof (Name), "peri%u", (UINT32)I + 1);
    if (EFI_ERROR (FdtDeviceGetClockRate (Live, Table, Name, &Rate)) || !Rate || (Rate > MAX_UINT32)) return;
    Rates[I] = (UINT32)Rate;
  }
  for (I = 0; I < Data->OppCount; I++) {
    if ((MultU64x32 (Data->Khz[I], 1000) == Rates[Transition - 1]) &&
        (Data->Microvolts[I] <= Data->Microvolts[0])) break;
  }
  if (I == Data->OppCount) {
    // Other bins may need a slower transition parent at their lowest voltage.
    for (I = 0; I < ARRAY_SIZE (Rates); I++)
      if (Rates[I] == MultU64x32 (Data->Khz[0], 1000)) break;
    if (I == ARRAY_SIZE (Rates)) return;
    Transition = I + 1;
  }
  AmlBufferInit (&Parents);
  for (I = 0; I < ARRAY_SIZE (Rates); I++) AmlGenInteger (&Parents, Rates[I]);
  SunxiDsdAddPackage (Extra, Count, "sunxi,gpu-dvfs-peri-hz", &Parents, ARRAY_SIZE (Rates));
  SunxiDsdAddInteger (Extra, Count, "sunxi,gpu-dvfs-transition-parent", Transition);
  AmlBufferFree (&Parents);
  DEBUG ((DEBUG_INFO, "PEP0 GPU parents: %u %u %u %u %u Hz, transition mux %u\n",
    Rates[0], Rates[1], Rates[2], Rates[3], Rates[4], (UINT32)Transition));
}

/**
  Append the GPU DVFS data block to Extra (the PEP0 _DSD properties), or
  nothing without complete data.
**/
VOID
SunxiGpuDvfsAddProperties (
  IN OUT AML_BUFFER          *Extra,
  IN OUT UINTN               *Count,
  IN     CONST ACPI_CONTEXT  *Context
  )
{
  GPU_DVFS_DATA Data;
  FDT_REGULATOR_PROTOCOL *Regulator;
  AML_BUFFER Khz, Uv;
  UINT32 BootUv;
  UINTN Index;
  CONST VOID *Live;
  UINT64 Reference;
  INT32 Gpu;

  if (!GpuDvfsRead (Context->Fdt, &Data)) return;

  //
  // The input of the GPU's own PLL. Not the CPU handoff's reference: the CPU
  // PLLs may run from another clock.
  //
  Live = FdtHelperGetHobFdt ();
  Gpu  = AcpiDtFindCompatible (Live, GPU_DVFS_COMPATIBLE);
  if ((Gpu < 0) ||
      EFI_ERROR (AcpiDtGetInteger (Live, FdtNodeOffsetByPhandle (Live, GpuDvfsPhandle (Live, Gpu, "operating-points-v2")),
                   "edk2,pll-reference-hz", &Reference)) ||
      (Reference == 0) || (Reference > MAX_UINT32))
  {
    DEBUG ((DEBUG_WARN, "%a: no GPU PLL reference; no GPU DVFS data\n", __func__));
    return;
  }

  Data.ReferenceHz = (UINT32)Reference;

  BootUv    = 0;
  Regulator = FdtDeviceFindProvider (FdtHelperGetHobFdt (), &gFdtRegulatorProtocolGuid, Data.RailPhandle);
  if ((Regulator == NULL) || (Regulator->GetVoltage == NULL) || EFI_ERROR (Regulator->GetVoltage (Regulator, &BootUv))) {
    BootUv = 0;
  }

  GpuAddParents (Extra, Count, &Data);
  AmlBufferInit (&Khz);
  AmlBufferInit (&Uv);
  for (Index = 0; Index < Data.OppCount; Index++) {
    AmlGenInteger (&Khz, Data.Khz[Index]);
    AmlGenInteger (&Uv, Data.Microvolts[Index]);
  }

  SunxiDsdAddInteger (Extra, Count, "sunxi,gpu-dvfs-data-version", GPU_DVFS_DATA_VERSION);
  SunxiDsdAddInteger (Extra, Count, "sunxi,gpu-dvfs-reference-hz", Data.ReferenceHz);
  SunxiDsdAddString (Extra, Count, "sunxi,gpu-dvfs-vf-bin", Data.VfBin);
  SunxiDsdAddString (Extra, Count, "sunxi,gpu-dvfs-rail", Data.Rail);
  SunxiDsdAddPackage (Extra, Count, "sunxi,gpu-dvfs-opp-khz", &Khz, Data.OppCount);
  SunxiDsdAddPackage (Extra, Count, "sunxi,gpu-dvfs-opp-uv", &Uv, Data.OppCount);
  if (BootUv != 0) {
    SunxiDsdAddInteger (Extra, Count, "sunxi,gpu-dvfs-boot-uv", BootUv);
  }
  AmlBufferFree (&Khz);
  AmlBufferFree (&Uv);

  DEBUG ((
    DEBUG_INFO,
    "%a: GPU DVFS data v%u, %a, %u Hz, rail %a (boot %u uV), %u OPPs %u..%u kHz\n",
    __func__, GPU_DVFS_DATA_VERSION, Data.VfBin, Data.ReferenceHz, Data.Rail, BootUv,
    Data.OppCount, Data.Khz[0], Data.Khz[Data.OppCount - 1]
  ));
}
