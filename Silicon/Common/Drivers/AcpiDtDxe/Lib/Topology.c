/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "AcpiTablesDxe.h"
#include "AcpiDt.h"
#include "Topology.h"

STATIC
VOID
TopologyReadClusters (
  IN     CONST VOID     *Fdt,
  IN OUT ACPI_TOPOLOGY  *Topology
  )
{
  CONST UINT32 *Phandle;
  INT32 CpuMap, Cluster, Core, Target, Length;
  UINTN Index;
  Topology->ClusterCount = 1;
  Topology->Clusters[0].DtNode = -1;
  Topology->Clusters[0].CoreCount = (UINT32)Topology->CoreCount;
  CpuMap = fdt_path_offset (Fdt, "/cpus/cpu-map");
  if (CpuMap < 0) {
    DEBUG ((DEBUG_WARN, "%a: no cpu-map; one cluster of %u cores\n", __func__, (UINT32)Topology->CoreCount));
    return;
  }
  Topology->ClusterCount = 0;
  fdt_for_each_subnode (Cluster, Fdt, CpuMap) {
    if (Topology->ClusterCount >= ACPI_MAX_CLUSTERS) {
      DEBUG ((
        DEBUG_WARN,
        "%a: more than %u clusters; the rest are ignored\n",
        __func__, (UINT32)ACPI_MAX_CLUSTERS
      ));
      break;
    }
    Topology->Clusters[Topology->ClusterCount].DtNode = Cluster;
    Topology->Clusters[Topology->ClusterCount].CoreCount = 0;
    fdt_for_each_subnode (Core, Fdt, Cluster) {
      Phandle = fdt_getprop (Fdt, Core, "cpu", &Length);
      if (!Phandle || (Length != sizeof (UINT32))) continue;
      Target = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (*Phandle));
      for (Index = 0; Index < Topology->CoreCount; Index++) {
        if (Topology->Cores[Index].DtNode == Target) {
          Topology->Cores[Index].Cluster = (UINT32)Topology->ClusterCount;
          Topology->Clusters[Topology->ClusterCount].CoreCount++;
          break;
        }
      }
    }
    Topology->ClusterCount++;
  }
  if (Topology->ClusterCount == 0) {
    Topology->ClusterCount = 1;
    Topology->Clusters[0].DtNode = -1;
    Topology->Clusters[0].CoreCount = (UINT32)Topology->CoreCount;
  }
}

EFI_STATUS
AcpiTopologyRead (
  IN  CONST VOID     *Fdt,
  OUT ACPI_TOPOLOGY  *Topology
  )
{
  CONST CHAR8 *DeviceType;
  ACPI_CORE *Core;
  UINT64 Mpidr;
  INT32 CpusNode, Node;
  UINTN Count = 0;
  ZeroMem (Topology, sizeof (*Topology));
  CpusNode = fdt_path_offset (Fdt, "/cpus");
  if (CpusNode < 0) return EFI_NOT_FOUND;
  fdt_for_each_subnode (Node, Fdt, CpusNode) {
    DeviceType = fdt_getprop (Fdt, Node, "device_type", NULL);
    if (DeviceType && (AsciiStrCmp (DeviceType, "cpu") == 0)) Count++;
  }
  if (Count == 0) return EFI_NOT_FOUND;
  if (!(Topology->Cores = AllocateZeroPool (Count * sizeof (*Topology->Cores))))
    return EFI_OUT_OF_RESOURCES;
  fdt_for_each_subnode (Node, Fdt, CpusNode) {
    DeviceType = fdt_getprop (Fdt, Node, "device_type", NULL);
    if (!DeviceType || (AsciiStrCmp (DeviceType, "cpu") != 0)) continue;
    if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Mpidr, NULL))) {
      DEBUG ((DEBUG_ERROR, "%a: %a has no reg, so no MPIDR\n", __func__, fdt_get_name (Fdt, Node, NULL)));
      AcpiTopologyFree (Topology);
      return EFI_UNSUPPORTED;
    }
    Core = &Topology->Cores[Topology->CoreCount];
    Core->DtNode = Node;
    Core->Uid = (UINT32)Topology->CoreCount;
    Core->Mpidr = Mpidr;
    Core->Cluster = 0;
    Core->Enabled = AcpiDtIsEnabled (Fdt, Node);
    Topology->CoreCount++;
  }
  TopologyReadClusters (Fdt, Topology);
  DEBUG ((
    DEBUG_INFO,
    "%a: %u cores in %u clusters\n",
    __func__, (UINT32)Topology->CoreCount, (UINT32)Topology->ClusterCount
  ));
  return EFI_SUCCESS;
}

VOID
AcpiTopologyFree (
  IN OUT ACPI_TOPOLOGY  *Topology
  )
{
  if (Topology->Cores) FreePool (Topology->Cores);
  ZeroMem (Topology, sizeof (*Topology));
}

UINTN
AcpiTopologyEnabledCount (
  IN CONST ACPI_TOPOLOGY  *Topology
  )
{
  UINTN Count = 0, Index;
  for (Index = 0; Index < Topology->CoreCount; Index++)
    if (Topology->Cores[Index].Enabled) Count++;
  return Count;
}
