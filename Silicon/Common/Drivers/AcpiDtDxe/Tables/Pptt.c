/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "AcpiTablesDxe.h"
#include "AcpiDt.h"
#include <Library/PrintLib.h>

#define PPTT_SIGNATURE  SIGNATURE_32 ('P', 'P', 'T', 'T')
#define PPTT_REVISION   3

#define PPTT_TYPE_PROCESSOR  0
#define PPTT_TYPE_CACHE      1

#define PPTT_FLAG_PHYSICAL_PACKAGE    BIT0
#define PPTT_FLAG_PROCESSOR_ID_VALID  BIT1
#define PPTT_FLAG_IS_THREAD           BIT2
#define PPTT_FLAG_IS_LEAF             BIT3
#define PPTT_FLAG_IDENTICAL           BIT4

#define PPTT_CACHE_SIZE_VALID    BIT0
#define PPTT_CACHE_SETS_VALID    BIT1
#define PPTT_CACHE_ASSOC_VALID   BIT2
#define PPTT_CACHE_ALLOC_VALID   BIT3
#define PPTT_CACHE_TYPE_VALID    BIT4
#define PPTT_CACHE_POLICY_VALID  BIT5
#define PPTT_CACHE_LINE_VALID    BIT6
#define PPTT_CACHE_ID_VALID      BIT7

#define PPTT_CACHE_READ_WRITE   0x2
#define PPTT_CACHE_DATA         0x0
#define PPTT_CACHE_INSTRUCTION  0x1
#define PPTT_CACHE_UNIFIED      0x2

#define PPTT_NO_NODE  (-1)

#pragma pack(1)
typedef struct {
  UINT8     Type;
  UINT8     Length;
  UINT16    Reserved;
  UINT32    Flags;
  UINT32    Parent;
  UINT32    AcpiProcessorId;
  UINT32    PrivateResourceCount;
} PPTT_PROCESSOR;

typedef struct {
  UINT8     Type;
  UINT8     Length;
  UINT16    Reserved;
  UINT32    Flags;
  UINT32    NextLevel;
  UINT32    Size;
  UINT32    Sets;
  UINT8     Associativity;
  UINT8     Attributes;
  UINT16    LineSize;
  UINT32    CacheId;
} PPTT_CACHE;
#pragma pack()

ACPI_VERIFY (sizeof (PPTT_PROCESSOR) == 20, PpttProcessorNodeIs20Bytes);
ACPI_VERIFY (sizeof (PPTT_CACHE) == 28, PpttCacheNodeIs28Bytes);

typedef struct {
  INT32     L2;
  BOOLEAN   Shared;
  UINT32    L2Offset;
} PPTT_CLUSTER_CACHE;

STATIC
INT32
PpttNextLevel (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  UINT64 Phandle;
  if (Node < 0) return PPTT_NO_NODE;
  if (EFI_ERROR (AcpiDtGetInteger (Fdt, Node, "next-level-cache", &Phandle))) return PPTT_NO_NODE;
  return AcpiDtNodeByPhandle (Fdt, (UINT32)Phandle);
}

STATIC
UINT64
PpttCacheProperty (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Prefix,
  IN CONST CHAR8  *Name
  )
{
  CHAR8 Property[40];
  UINT64 Value;
  AsciiSPrint (Property, sizeof (Property), "%acache-%a", Prefix, Name);
  if (EFI_ERROR (AcpiDtGetInteger (Fdt, Node, Property, &Value))) return 0;
  return Value;
}

STATIC
BOOLEAN
PpttHasCache (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Prefix
  )
{
  return (Node >= 0) && (PpttCacheProperty (Fdt, Node, Prefix, "size") != 0);
}

STATIC
VOID
PpttWriteProcessor (
  OUT PPTT_PROCESSOR  *Node,
  IN  UINT32          Flags,
  IN  UINT32          Parent,
  IN  UINT32          Uid,
  IN  CONST UINT32    *Resources,
  IN  UINT32          ResourceCount
  )
{
  ZeroMem (Node, sizeof (*Node) + ResourceCount * sizeof (UINT32));
  Node->Type                 = PPTT_TYPE_PROCESSOR;
  Node->Length               = (UINT8)(sizeof (*Node) + ResourceCount * sizeof (UINT32));
  Node->Flags                = Flags;
  Node->Parent               = Parent;
  Node->AcpiProcessorId      = Uid;
  Node->PrivateResourceCount = ResourceCount;
  if (ResourceCount != 0) CopyMem (Node + 1, Resources, ResourceCount * sizeof (UINT32));
}

STATIC
VOID
PpttWriteCache (
  OUT PPTT_CACHE   *Cache,
  IN  CONST VOID   *Fdt,
  IN  INT32        Node,
  IN  CONST CHAR8  *Prefix,
  IN  UINT8        Kind,
  IN  UINT32       NextLevel,
  IN  UINT32       Id
  )
{
  UINT64 Size = PpttCacheProperty (Fdt, Node, Prefix, "size");
  UINT64 Sets = PpttCacheProperty (Fdt, Node, Prefix, "sets");
  UINT64 Line = PpttCacheProperty (Fdt, Node, Prefix, "line-size");
  ZeroMem (Cache, sizeof (*Cache));
  Cache->Type       = PPTT_TYPE_CACHE;
  Cache->Length     = (UINT8)sizeof (*Cache);
  Cache->Flags      = PPTT_CACHE_ALLOC_VALID | PPTT_CACHE_TYPE_VALID | PPTT_CACHE_POLICY_VALID | PPTT_CACHE_ID_VALID;
  Cache->NextLevel  = NextLevel;
  Cache->Attributes = (UINT8)(PPTT_CACHE_READ_WRITE | (Kind << 2));
  Cache->CacheId    = Id;
  if ((Size != 0) && (Size <= MAX_UINT32)) {
    Cache->Size   = (UINT32)Size;
    Cache->Flags |= PPTT_CACHE_SIZE_VALID;
  }
  if ((Sets != 0) && (Sets <= MAX_UINT32)) {
    Cache->Sets   = (UINT32)Sets;
    Cache->Flags |= PPTT_CACHE_SETS_VALID;
  }
  if ((Line != 0) && (Line <= MAX_UINT16)) {
    Cache->LineSize = (UINT16)Line;
    Cache->Flags   |= PPTT_CACHE_LINE_VALID;
  }
  if ((Size != 0) && (Sets != 0) && (Line != 0) && ((Size % (Sets * Line)) == 0) && ((Size / (Sets * Line)) <= MAX_UINT8)) {
    Cache->Associativity = (UINT8)(Size / (Sets * Line));
    Cache->Flags        |= PPTT_CACHE_ASSOC_VALID;
  }
}

EFI_STATUS
EFIAPI
GeneratePptt (
  IN  CONST ACPI_CONTEXT           *Context,
  OUT EFI_ACPI_DESCRIPTION_HEADER  **Table
  )
{
  EFI_ACPI_DESCRIPTION_HEADER *Header;
  PPTT_CLUSTER_CACHE Clusters[ACPI_MAX_CLUSTERS];
  UINT32 ClusterOffset[ACPI_MAX_CLUSTERS];
  UINT32 Resources[2];
  UINT32 PackageOffset, Offset, CacheOffset, L3Offset, CoreCache, CacheId, CacheCount, ResourceCount, ResourceTotal;
  UINTN Length, Index, Cluster;
  INT32 L3, Next, Core;
  BOOLEAN L1, PrivateL2;
  CONST VOID *Fdt = Context->Fdt;
  CONST ACPI_TOPOLOGY *Topology = &Context->Topology;
  if ((Topology->CoreCount == 0) || (Topology->ClusterCount == 0)) {
    DEBUG ((DEBUG_WARN, "%a: the tree describes no processors\n", __func__));
    return EFI_UNSUPPORTED;
  }
  for (Cluster = 0; Cluster < Topology->ClusterCount; Cluster++) {
    Clusters[Cluster].L2     = PPTT_NO_NODE;
    Clusters[Cluster].Shared = TRUE;
  }
  for (Index = 0; Index < Topology->CoreCount; Index++) {
    PPTT_CLUSTER_CACHE *Entry = &Clusters[Topology->Cores[Index].Cluster];
    Next = PpttNextLevel (Fdt, Topology->Cores[Index].DtNode);
    if (!PpttHasCache (Fdt, Next, "")) Next = PPTT_NO_NODE;
    if (Entry->L2 == PPTT_NO_NODE) {
      Entry->L2 = Next;
    } else if (Entry->L2 != Next) {
      Entry->Shared = FALSE;
    }
  }
  L3 = PpttNextLevel (Fdt, Clusters[0].L2);
  if (!PpttHasCache (Fdt, L3, "")) L3 = PPTT_NO_NODE;
  for (Cluster = 0; Cluster < Topology->ClusterCount; Cluster++) {
    if (!Clusters[Cluster].Shared || (PpttNextLevel (Fdt, Clusters[Cluster].L2) != L3)) L3 = PPTT_NO_NODE;
  }
  Length = sizeof (*Header) + sizeof (PPTT_PROCESSOR) * (1 + Topology->ClusterCount + Topology->CoreCount);
  CacheCount = 0;
  if (L3 != PPTT_NO_NODE) CacheCount++;
  for (Cluster = 0; Cluster < Topology->ClusterCount; Cluster++) {
    if (Clusters[Cluster].Shared && (Clusters[Cluster].L2 != PPTT_NO_NODE)) CacheCount++;
  }
  ResourceTotal = 0;
  for (Index = 0; Index < Topology->CoreCount; Index++) {
    Core = Topology->Cores[Index].DtNode;
    if (PpttHasCache (Fdt, Core, "i-")) ResourceTotal++;
    if (PpttHasCache (Fdt, Core, "d-")) ResourceTotal++;
    if (!Clusters[Topology->Cores[Index].Cluster].Shared && PpttHasCache (Fdt, PpttNextLevel (Fdt, Core), "")) CacheCount++;
  }
  CacheCount += ResourceTotal;
  if (L3 != PPTT_NO_NODE) ResourceTotal++;
  for (Cluster = 0; Cluster < Topology->ClusterCount; Cluster++) {
    if (Clusters[Cluster].Shared && (Clusters[Cluster].L2 != PPTT_NO_NODE)) ResourceTotal++;
  }
  Length += CacheCount * sizeof (PPTT_CACHE) + ResourceTotal * sizeof (UINT32);
  if (!(Header = AllocateZeroPool (Length))) return EFI_OUT_OF_RESOURCES;
  AcpiInitHeader (
    Header,
    PPTT_SIGNATURE,
    (UINT32)Length,
    PPTT_REVISION,
    ACPI_CREATOR_ID_EDK2
  );
  CacheOffset = (UINT32)(Length - CacheCount * sizeof (PPTT_CACHE));
  CacheId = 1;
  L3Offset = 0;
  if (L3 != PPTT_NO_NODE) {
    L3Offset = CacheOffset;
    PpttWriteCache ((VOID *)((UINT8 *)Header + CacheOffset), Fdt, L3, "", PPTT_CACHE_UNIFIED, 0, CacheId++);
    CacheOffset += (UINT32)sizeof (PPTT_CACHE);
  }
  for (Cluster = 0; Cluster < Topology->ClusterCount; Cluster++) {
    Clusters[Cluster].L2Offset = 0;
    if (Clusters[Cluster].Shared && (Clusters[Cluster].L2 != PPTT_NO_NODE)) {
      Clusters[Cluster].L2Offset = CacheOffset;
      PpttWriteCache ((VOID *)((UINT8 *)Header + CacheOffset), Fdt, Clusters[Cluster].L2, "", PPTT_CACHE_UNIFIED, 0, CacheId++);
      CacheOffset += (UINT32)sizeof (PPTT_CACHE);
    }
  }
  Offset = (UINT32)sizeof (*Header);
  PackageOffset = Offset;
  ResourceCount = 0;
  if (L3Offset != 0) Resources[ResourceCount++] = L3Offset;
  PpttWriteProcessor ((VOID *)((UINT8 *)Header + Offset), PPTT_FLAG_PHYSICAL_PACKAGE, 0, 0, Resources, ResourceCount);
  Offset += (UINT32)(sizeof (PPTT_PROCESSOR) + ResourceCount * sizeof (UINT32));
  for (Cluster = 0; Cluster < Topology->ClusterCount; Cluster++) {
    ClusterOffset[Cluster] = Offset;
    ResourceCount = 0;
    if (Clusters[Cluster].L2Offset != 0) Resources[ResourceCount++] = Clusters[Cluster].L2Offset;
    PpttWriteProcessor ((VOID *)((UINT8 *)Header + Offset), PPTT_FLAG_IDENTICAL, PackageOffset, 0, Resources, ResourceCount);
    Offset += (UINT32)(sizeof (PPTT_PROCESSOR) + ResourceCount * sizeof (UINT32));
  }
  for (Index = 0; Index < Topology->CoreCount; Index++) {
    Core = Topology->Cores[Index].DtNode;
    Cluster = Topology->Cores[Index].Cluster;
    PrivateL2 = !Clusters[Cluster].Shared && PpttHasCache (Fdt, PpttNextLevel (Fdt, Core), "");
    CoreCache = 0;
    ResourceCount = 0;
    if (PrivateL2) {
      CoreCache = CacheOffset;
      PpttWriteCache ((VOID *)((UINT8 *)Header + CacheOffset), Fdt, PpttNextLevel (Fdt, Core), "", PPTT_CACHE_UNIFIED, 0, CacheId++);
      CacheOffset += (UINT32)sizeof (PPTT_CACHE);
    }
    L1 = PpttHasCache (Fdt, Core, "i-");
    if (L1) {
      PpttWriteCache ((VOID *)((UINT8 *)Header + CacheOffset), Fdt, Core, "i-", PPTT_CACHE_INSTRUCTION, CoreCache, CacheId++);
      Resources[ResourceCount++] = CacheOffset;
      CacheOffset += (UINT32)sizeof (PPTT_CACHE);
    }
    L1 = PpttHasCache (Fdt, Core, "d-");
    if (L1) {
      PpttWriteCache ((VOID *)((UINT8 *)Header + CacheOffset), Fdt, Core, "d-", PPTT_CACHE_DATA, CoreCache, CacheId++);
      Resources[ResourceCount++] = CacheOffset;
      CacheOffset += (UINT32)sizeof (PPTT_CACHE);
    }
    PpttWriteProcessor (
      (VOID *)((UINT8 *)Header + Offset),
      PPTT_FLAG_PROCESSOR_ID_VALID | PPTT_FLAG_IS_LEAF,
      ClusterOffset[Cluster],
      Topology->Cores[Index].Uid,
      Resources,
      ResourceCount
    );
    Offset += (UINT32)(sizeof (PPTT_PROCESSOR) + ResourceCount * sizeof (UINT32));
  }
  ASSERT (Offset == Length - CacheCount * sizeof (PPTT_CACHE));
  ASSERT (CacheOffset == Length);
  DEBUG ((
    DEBUG_INFO,
    "%a: 1 package, %u clusters, %u cores, %u cache nodes, L3 %a\n",
    __func__, (UINT32)Topology->ClusterCount, (UINT32)Topology->CoreCount, CacheCount,
    (L3 != PPTT_NO_NODE) ? "shared" : "none"
  ));
  *Table = Header;
  return EFI_SUCCESS;
}
