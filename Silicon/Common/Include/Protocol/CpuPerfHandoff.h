/** @file
  CPU performance handoff: what the SoC's CPU clock driver resolved and
  verified about the CPU / interconnect performance domains (reference
  clock, voltage bin, operating points, handoff state), for the ACPI
  generator. Grants nothing: the ACPI generator publishes data only.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef CPU_PERF_HANDOFF_H_
#define CPU_PERF_HANDOFF_H_

#include <Uefi.h>

#define CPU_PERF_HANDOFF_REVISION  1

#define CPU_PERF_MAX_DOMAINS  4
#define CPU_PERF_MAX_CPUS     16
#define CPU_PERF_MAX_OPPS     32

typedef struct _CPU_PERF_HANDOFF_PROTOCOL CPU_PERF_HANDOFF_PROTOCOL;

typedef struct {
  CONST CHAR8    *Name;                              // "cpu-l", "cpu-b", "dsu"
  CONST CHAR8    *Rail;                              // regulator-name of the supply
  UINT32         CpuCount;                           // 0: not a CPU domain
  INT32          CpuNodes[CPU_PERF_MAX_CPUS];        // /cpus nodes in the FDT HOB
  UINT32         OppCount;                           // ascending, unique
  UINT32         Khz[CPU_PERF_MAX_OPPS];
  UINT32         Microvolts[CPU_PERF_MAX_OPPS];      // this domain's requirement
  UINT32         ActualKhz;                          // last Sample; 0 = unverified
  UINT32         RailMicrovolts;                     // last Sample; 0 = unread
  UINT32         FixedRailMicrovolts;                // rail held here by firmware; 0 = not fixed
  UINT32         MaxTransitionNs;                    // measured, 0 = not measured
} CPU_PERF_DOMAIN;

/**
  Re-read every domain's effective clock and rail voltage into ActualKhz /
  RailMicrovolts (0 where a reading fails or the clock is not on a locked
  source).
**/
typedef
EFI_STATUS
(EFIAPI *CPU_PERF_HANDOFF_SAMPLE)(
  IN CPU_PERF_HANDOFF_PROTOCOL  *This
  );

struct _CPU_PERF_HANDOFF_PROTOCOL {
  UINT32                     Revision;               // CPU_PERF_HANDOFF_REVISION
  UINT32                     ReferenceHz;            // verified PLL reference
  CHAR8                      VfBin[16];              // voltage bin key of the OPP tables
  UINT32                     DomainCount;
  CPU_PERF_DOMAIN            Domains[CPU_PERF_MAX_DOMAINS];
  CPU_PERF_HANDOFF_SAMPLE    Sample;
};

extern EFI_GUID  gCpuPerfHandoffProtocolGuid;

#endif // CPU_PERF_HANDOFF_H_
