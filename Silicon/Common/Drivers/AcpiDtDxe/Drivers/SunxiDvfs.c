/** @file
  Allwinner CPU DVFS data in the PEP0 _DSD (windows-sunxi
  docs/acpi-interface.md section 4.1, data version 1), from the CPU
  performance handoff of the SoC's CPU clock driver (Sun60iCpuPllDxe).

  Data only: no PLL / regulator _CRS, _CPC or PCC. The CPU cohorts are the
  MADT processor UIDs of each domain's /cpus nodes. The boot sample
  (dvfs-boot-khz / -uv) is taken here, at ReadyToBoot, and published only
  when every clock and both rails read back. The fixed-voltage pair
  (dvfs-fixed-voltage, dvfs-fixed-rail-uv) is not published: section 4.1
  keeps it disabled until the owner has verified the transport.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/PrintLib.h>
#include <Protocol/CpuPerfHandoff.h>
#include "Sunxi.h"

#define DVFS_DATA_VERSION  1

//
// Section 4.1 fixes the domains and their order.
//
STATIC CONST CHAR8 *CONST  mDomainNames[] = { "cpu-l", "cpu-b", "dsu" };

STATIC
VOID
DvfsAddIntegers (
  IN OUT AML_BUFFER    *Extra,
  IN OUT UINTN         *Count,
  IN     CONST CHAR8   *Name,
  IN     CONST UINT32  *Values,
  IN     UINTN         ValueCount
  )
{
  AML_BUFFER Elements;
  UINTN Index;

  AmlBufferInit (&Elements);
  for (Index = 0; Index < ValueCount; Index++) AmlGenInteger (&Elements, Values[Index]);
  SunxiDsdAddPackage (Extra, Count, Name, &Elements, ValueCount);
  AmlBufferFree (&Elements);
}

STATIC
VOID
DvfsAddStrings (
  IN OUT AML_BUFFER          *Extra,
  IN OUT UINTN               *Count,
  IN     CONST CHAR8         *Name,
  IN     CONST CHAR8 *CONST  *Values,
  IN     UINTN               ValueCount
  )
{
  AML_BUFFER Elements;
  UINTN Index;

  AmlBufferInit (&Elements);
  for (Index = 0; Index < ValueCount; Index++) AmlGenString (&Elements, Values[Index]);
  SunxiDsdAddPackage (Extra, Count, Name, &Elements, ValueCount);
  AmlBufferFree (&Elements);
}

//
// MADT UIDs of the domain's CPUs; FALSE if one is not in the topology.
//
STATIC
BOOLEAN
DvfsUids (
  IN  CONST ACPI_TOPOLOGY    *Topology,
  IN  CONST CPU_PERF_DOMAIN  *Domain,
  OUT UINT32                 *Uids
  )
{
  UINTN Cpu, Core;

  for (Cpu = 0; Cpu < Domain->CpuCount; Cpu++) {
    for (Core = 0; (Core < Topology->CoreCount) && (Topology->Cores[Core].DtNode != Domain->CpuNodes[Cpu]); Core++);
    if (Core == Topology->CoreCount) return FALSE;
    Uids[Cpu] = Topology->Cores[Core].Uid;
  }
  return TRUE;
}

/**
  Append the CPU DVFS data block to Extra (the PEP0 _DSD properties), or
  nothing without a complete handoff.
**/
VOID
SunxiDvfsAddProperties (
  IN OUT AML_BUFFER          *Extra,
  IN OUT UINTN               *Count,
  IN     CONST ACPI_CONTEXT  *Context
  )
{
  CPU_PERF_HANDOFF_PROTOCOL *Handoff;
  CONST CPU_PERF_DOMAIN *Domain;
  CONST CHAR8 *Rails[ARRAY_SIZE (mDomainNames)];
  UINT32 Uids[2][CPU_PERF_MAX_CPUS];
  UINT32 BootKhz[ARRAY_SIZE (mDomainNames)], BootUv[ARRAY_SIZE (mDomainNames)];
  BOOLEAN Boot;
  CHAR8 Name[48];
  UINTN Index, Core, Used;

  if (EFI_ERROR (gBS->LocateProtocol (&gCpuPerfHandoffProtocolGuid, NULL, (VOID **)&Handoff)) ||
      (Handoff->Revision != CPU_PERF_HANDOFF_REVISION) || (Handoff->DomainCount != ARRAY_SIZE (mDomainNames)))
  {
    return;
  }

  //
  // Exact domain set, CPU cohorts covering every MADT core once.
  //
  Used = 0;
  for (Index = 0; Index < ARRAY_SIZE (mDomainNames); Index++) {
    Domain = &Handoff->Domains[Index];
    if ((AsciiStrCmp (Domain->Name, mDomainNames[Index]) != 0) || (Domain->Rail == NULL) || (Domain->OppCount == 0) ||
        ((Index < 2) != (Domain->CpuCount != 0)) || ((Index < 2) && !DvfsUids (&Context->Topology, Domain, Uids[Index])))
    {
      DEBUG ((DEBUG_WARN, "%a: domain %a inconsistent; no DVFS data\n", __func__, mDomainNames[Index]));
      return;
    }
    Used     += Domain->CpuCount;
    Rails[Index] = Domain->Rail;
  }
  if (Used != Context->Topology.CoreCount) {
    DEBUG ((DEBUG_WARN, "%a: %u of %u MADT CPUs in a domain; no DVFS data\n", __func__, (UINT32)Used, (UINT32)Context->Topology.CoreCount));
    return;
  }
  for (Core = 0; Core < Handoff->Domains[0].CpuCount; Core++) {
    for (Index = 0; Index < Handoff->Domains[1].CpuCount; Index++) {
      if (Uids[0][Core] == Uids[1][Index]) return;
    }
  }

  //
  // Boot sample: fresh, complete, and the two DCDC5 readings agree.
  //
  Boot = !EFI_ERROR (Handoff->Sample (Handoff));
  for (Index = 0; Index < ARRAY_SIZE (mDomainNames); Index++) {
    BootKhz[Index] = Handoff->Domains[Index].ActualKhz;
    BootUv[Index]  = Handoff->Domains[Index].RailMicrovolts;
    Boot = Boot && (BootKhz[Index] != 0) && (BootUv[Index] != 0);
  }
  Boot = Boot && (AsciiStrCmp (Rails[0], Rails[2]) == 0) && (BootUv[0] == BootUv[2]);

  SunxiDsdAddInteger (Extra, Count, "sunxi,dvfs-data-version", DVFS_DATA_VERSION);
  SunxiDsdAddInteger (Extra, Count, "sunxi,dvfs-reference-hz", Handoff->ReferenceHz);
  SunxiDsdAddString (Extra, Count, "sunxi,dvfs-vf-bin", Handoff->VfBin);
  DvfsAddStrings (Extra, Count, "sunxi,dvfs-domains", mDomainNames, ARRAY_SIZE (mDomainNames));
  DvfsAddStrings (Extra, Count, "sunxi,dvfs-rails", Rails, ARRAY_SIZE (mDomainNames));
  for (Index = 0; Index < 2; Index++) {
    AsciiSPrint (Name, sizeof (Name), "sunxi,dvfs-%a-uids", mDomainNames[Index]);
    DvfsAddIntegers (Extra, Count, Name, Uids[Index], Handoff->Domains[Index].CpuCount);
  }
  for (Index = 0; Index < ARRAY_SIZE (mDomainNames); Index++) {
    Domain = &Handoff->Domains[Index];
    AsciiSPrint (Name, sizeof (Name), "sunxi,dvfs-opp-%a-khz", mDomainNames[Index]);
    DvfsAddIntegers (Extra, Count, Name, Domain->Khz, Domain->OppCount);
    AsciiSPrint (Name, sizeof (Name), "sunxi,dvfs-opp-%a-uv", mDomainNames[Index]);
    DvfsAddIntegers (Extra, Count, Name, Domain->Microvolts, Domain->OppCount);
  }
  if (Boot) {
    DvfsAddIntegers (Extra, Count, "sunxi,dvfs-boot-khz", BootKhz, ARRAY_SIZE (mDomainNames));
    DvfsAddIntegers (Extra, Count, "sunxi,dvfs-boot-uv", BootUv, ARRAY_SIZE (mDomainNames));
  }

  DEBUG ((
    DEBUG_INFO,
    "%a: DVFS data v%u, %a, %u Hz; cpu-l %u CPUs / %u OPPs, cpu-b %u / %u, dsu %u OPPs; boot %u/%u/%u kHz %u/%u/%u uV%a\n",
    __func__, DVFS_DATA_VERSION, Handoff->VfBin, Handoff->ReferenceHz,
    Handoff->Domains[0].CpuCount, Handoff->Domains[0].OppCount, Handoff->Domains[1].CpuCount, Handoff->Domains[1].OppCount,
    Handoff->Domains[2].OppCount, BootKhz[0], BootKhz[1], BootKhz[2], BootUv[0], BootUv[1], BootUv[2], Boot ? "" : " (not published)"
  ));
}

/**
  Append the PMIC consumer rows (sunxi,regulator-consumer-paths / -rails /
  -permissions) that let sunxi_pep (\_SB.PEP0) scale each CPU DVFS rail the
  PMIC names: enable (bit 0), voltage (bit 1) and the voltage of a protected
  or firmware-enabled rail (bit 3), never disable. CPU rows only when
  the CPU PLL handoff is complete; the GPU supply row only when
  SunxiGpuDvfs.c finds complete data.
**/
VOID
SunxiDvfsAddPmicConsumers (
  IN OUT AML_BUFFER         *Extra,
  IN OUT UINTN              *Count,
  IN     CONST VOID         *Fdt,
  IN     CONST CHAR8 *CONST *RailNames,
  IN     UINTN              RailCount
  )
{
  CPU_PERF_HANDOFF_PROTOCOL *Handoff = NULL;
  AML_BUFFER Paths, Rails, Rights;
  CONST CHAR8 *Name, *Seen[ARRAY_SIZE (mDomainNames) + 1];
  UINTN Index, Rail, Prior, Rows, CpuRows;
  BOOLEAN Cpu;

  Cpu = !EFI_ERROR (gBS->LocateProtocol (&gCpuPerfHandoffProtocolGuid, NULL, (VOID **)&Handoff)) &&
        (Handoff->Revision == CPU_PERF_HANDOFF_REVISION) && (Handoff->DomainCount == ARRAY_SIZE (mDomainNames));

  AmlBufferInit (&Paths);
  AmlBufferInit (&Rails);
  AmlBufferInit (&Rights);
  Rows = 0;
  for (Index = 0; Cpu && (Index < ARRAY_SIZE (mDomainNames)); Index++) {
    Name = Handoff->Domains[Index].Rail;
    if (Name == NULL) continue;
    for (Prior = 0; (Prior < Rows) && (AsciiStrCmp (Seen[Prior], Name) != 0); Prior++) {
    }
    if (Prior < Rows) continue;
    for (Rail = 0; (Rail < RailCount) && (AsciiStrCmp (RailNames[Rail], Name) != 0); Rail++) {
    }
    if (Rail == RailCount) {
      DEBUG ((DEBUG_WARN, "%a: %a rail %a is not on this PMIC\n", __func__, mDomainNames[Index], Name));
      continue;
    }
    AmlGenString (&Paths, "\\_SB.PEP0");
    AmlGenString (&Rails, Name);
    AmlGenInteger (&Rights, 0xB);
    Seen[Rows++] = Name;
  }
  CpuRows = Rows;

  //
  // The GPU supply, unless it is not on this PMIC or already a CPU row.
  //
  Name = SunxiGpuDvfsRail (Fdt);
  if (Name != NULL) {
    for (Prior = 0; (Prior < Rows) && (AsciiStrCmp (Seen[Prior], Name) != 0); Prior++) {
    }
    for (Rail = 0; (Rail < RailCount) && (AsciiStrCmp (RailNames[Rail], Name) != 0); Rail++) {
    }
    if (Prior < Rows) {
      DEBUG ((DEBUG_WARN, "%a: GPU rail %a is a CPU DVFS rail; no GPU row\n", __func__, Name));
    } else if (Rail < RailCount) {
      AmlGenString (&Paths, "\\_SB.PEP0");
      AmlGenString (&Rails, Name);
      AmlGenInteger (&Rights, 0xB);
      Seen[Rows++] = Name;
    }
  }

  if (Rows != 0) {
    SunxiDsdAddPackage (Extra, Count, "sunxi,regulator-consumer-paths", &Paths, Rows);
    SunxiDsdAddPackage (Extra, Count, "sunxi,regulator-consumer-rails", &Rails, Rows);
    SunxiDsdAddPackage (Extra, Count, "sunxi,regulator-consumer-permissions", &Rights, Rows);
    DEBUG ((DEBUG_INFO, "%a: PEP0 may scale %u CPU rail(s), %u GPU rail(s)\n", __func__, (UINT32)CpuRows, (UINT32)(Rows - CpuRows)));
  }
  AmlBufferFree (&Paths);
  AmlBufferFree (&Rails);
  AmlBufferFree (&Rights);
}
