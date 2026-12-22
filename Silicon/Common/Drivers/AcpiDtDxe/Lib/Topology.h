/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef TOPOLOGY_H_
#define TOPOLOGY_H_

#include <Uefi.h>

#define ACPI_MAX_CLUSTERS  8

typedef struct {
  INT32      DtNode;
  UINT32     Uid;
  UINT64     Mpidr;
  UINT32     Cluster;
  BOOLEAN    Enabled;
} ACPI_CORE;

typedef struct {
  INT32     DtNode;
  UINT32    CoreCount;
} ACPI_CLUSTER;

typedef struct {
  ACPI_CORE       *Cores;
  UINTN           CoreCount;
  ACPI_CLUSTER    Clusters[ACPI_MAX_CLUSTERS];
  UINTN           ClusterCount;
} ACPI_TOPOLOGY;

EFI_STATUS
AcpiTopologyRead (
  IN  CONST VOID     *Fdt,
  OUT ACPI_TOPOLOGY  *Topology
  );

VOID
AcpiTopologyFree (
  IN OUT ACPI_TOPOLOGY  *Topology
  );

UINTN
AcpiTopologyEnabledCount (
  IN CONST ACPI_TOPOLOGY  *Topology
  );

#endif // TOPOLOGY_H_
