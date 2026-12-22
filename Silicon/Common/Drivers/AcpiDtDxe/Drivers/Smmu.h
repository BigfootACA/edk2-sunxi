/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef SMMU_H_
#define SMMU_H_

#include "AcpiDt.h"

#define ACPI_SMMU_MAX        8
#define ACPI_SMMU_CELLS_MAX  2
#define ACPI_SMMU_UNMAPPED_MAX  4

typedef struct {
  INT32      DtNode;
  UINT32     Phandle;
  UINT64     IommuCells;
  UINT64     Base;
  UINT64     Span;
  UINT32     Model;
  UINT32     GlobalCount;
  UINT32     ContextCount;
  BOOLEAN    CoherentWalk;
} ACPI_SMMU;

typedef struct _ACPI_SMMUS {
  ACPI_SMMU    Entries[ACPI_SMMU_MAX];
  UINTN        Count;
  UINTN        Published;
  CONST CHAR8  *Unmapped[ACPI_SMMU_UNMAPPED_MAX];
  UINTN        UnmappedCount;
} ACPI_SMMUS;

#endif // SMMU_H_
