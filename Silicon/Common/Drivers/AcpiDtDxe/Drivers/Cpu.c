/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "AcpiTablesDxe.h"
#include "Dsdt.h"

#define CPU_SYSTEM_NAME    "SYSM"
#define CPU_CONTAINER_HID  "ACPI0010"
#define CPU_PROCESSOR_HID  "ACPI0007"

#define CPU_SYSTEM_UID        0x00100000
#define CPU_CLUSTER_UID_BASE  0x00110000

#define CPU_STA_PRESENT      0x0F
#define CPU_STA_DISABLED     0x0D
#define CPU_MAX_PER_CLUSTER  100

STATIC
VOID
CpuBegin (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context
  )
{
  CONST ACPI_CORE *Core;
  AML_BUFFER System, Cluster, Processor;
  CHAR8 Name[5], Path[ACPI_NAMESPACE_PATH_MAX];
  INT32 FirstCore;
  UINTN ClusterIndex, Index, Seat;
  CONST ACPI_TOPOLOGY *Topology = &Context->Topology;
  if (Topology->CoreCount == 0) return;
  AmlBufferInit (&System);
  AmlGenNameString8 (&System, "_HID", CPU_CONTAINER_HID);
  AmlGenNameInteger (&System, "_UID", CPU_SYSTEM_UID);
  DsdtAddContainerLpi (&System, Context, Topology->Cores[0].DtNode, DSDT_LPI_LEVEL_SYSTEM, 0);
  for (ClusterIndex = 0; ClusterIndex < Topology->ClusterCount; ClusterIndex++) {
    for (Index = 0; Index < Topology->CoreCount; Index++)
      if ((Topology->Cores[Index].Cluster == ClusterIndex) && Topology->Cores[Index].Enabled) break;
    if (Index == Topology->CoreCount) {
      DEBUG ((
        DEBUG_INFO,
        "%a: cluster %u has no enabled core; no container\n",
        __func__, (UINT32)ClusterIndex
      ));
      continue;
    }
    AmlBufferInit (&Cluster);
    AmlGenNameString8 (&Cluster, "_HID", CPU_CONTAINER_HID);
    AmlGenNameInteger (&Cluster, "_UID", CPU_CLUSTER_UID_BASE + ClusterIndex);
    AmlGenNameInteger (&Cluster, "_STA", CPU_STA_PRESENT);
    FirstCore = -1;
    for (Index = 0; Index < Topology->CoreCount; Index++) {
      if (Topology->Cores[Index].Cluster == ClusterIndex) {
        FirstCore = Topology->Cores[Index].DtNode;
        break;
      }
    }
    if (FirstCore >= 0) DsdtAddContainerLpi (&Cluster, Context, FirstCore, DSDT_LPI_LEVEL_CLUSTER, ClusterIndex);
    Seat = 0;
    for (Index = 0; Index < Topology->CoreCount; Index++) {
      Core = &Topology->Cores[Index];
      if (Core->Cluster != ClusterIndex) continue;
      if (Seat >= CPU_MAX_PER_CLUSTER) {
        DEBUG ((
          DEBUG_ERROR,
          "%a: cluster %u has more than %u cores; the rest have no name\n",
          __func__, (UINT32)ClusterIndex, (UINT32)CPU_MAX_PER_CLUSTER
        ));
        break;
      }
      AmlBufferInit (&Processor);
      AmlGenNameString8 (&Processor, "_HID", CPU_PROCESSOR_HID);
      AmlGenNameInteger (&Processor, "_UID", Core->Uid);
      AmlGenNameInteger (&Processor, "_STA", Core->Enabled ? CPU_STA_PRESENT : CPU_STA_DISABLED);
      DsdtAddProcessorLpi (&Processor, Context, Core->DtNode, ClusterIndex, Seat);
      DsdtDeviceName (Name, "CPU", "CP", Seat);
      DsdtAddTreePath (&Processor, Context->Fdt, Core->DtNode);
      AmlGenDevice (&Cluster, Name, &Processor);
      AmlBufferFree (&Processor);
      DsdtDeviceName (Name, "CLS", "CL", ClusterIndex);
      AsciiStrCpyS (Path, sizeof (Path), DSDT_SYSTEM_BUS);
      AsciiStrCatS (Path, sizeof (Path), "." CPU_SYSTEM_NAME ".");
      AsciiStrCatS (Path, sizeof (Path), Name);
      DsdtDeviceName (Name, "CPU", "CP", Seat);
      AcpiNamespaceRecord (Context->Namespace, Core->DtNode, Path, Name);
      Seat++;
    }
    DsdtDeviceName (Name, "CLS", "CL", ClusterIndex);
    AmlGenDevice (&System, Name, &Cluster);
    AmlBufferFree (&Cluster);
  }
  AmlGenDevice (Scope, CPU_SYSTEM_NAME, &System);
  DEBUG ((
    DEBUG_INFO,
    "%a: %a with %u clusters and %u processors\n",
    __func__, CPU_SYSTEM_NAME, (UINT32)Topology->ClusterCount, (UINT32)Topology->CoreCount
  ));
  AmlBufferFree (&System);
}

CONST ACPI_DRIVER  gAcpiDriverCpu = {
  .Name  = "processors",
  .Begin = CpuBegin
};
