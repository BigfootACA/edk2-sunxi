/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ACPI_DT_H_
#define ACPI_DT_H_

#include "FdtCompat.h"

#define ACPI_DT_IRQ_EDGE_RISING   0x1
#define ACPI_DT_IRQ_EDGE_FALLING  0x2
#define ACPI_DT_IRQ_LEVEL_HIGH    0x4
#define ACPI_DT_IRQ_LEVEL_LOW     0x8

CONST VOID *
AcpiDtGetTree (
  VOID
  );

EFI_STATUS
AcpiDtGetReg (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  IN  UINTN       Index,
  OUT UINT64      *Base,
  OUT UINT64      *Size  OPTIONAL
  );

EFI_STATUS
AcpiDtGetRegByName (
  IN  CONST VOID   *Fdt,
  IN  INT32        Node,
  IN  CONST CHAR8  *Name,
  OUT UINT64       *Base,
  OUT UINT64       *Size  OPTIONAL
  );

EFI_STATUS
AcpiDtGetInterrupt (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  IN  UINTN       Index,
  OUT UINT32      *Gsiv,
  OUT UINT32      *DtFlags  OPTIONAL
  );

UINTN
AcpiDtInterruptCount (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  );

BOOLEAN
AcpiDtIsPciHostBridge (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  );

BOOLEAN
AcpiDtIsEnabled (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  );

INT32
AcpiDtParent (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  );

INT32
AcpiDtNodeByPhandle (
  IN CONST VOID  *Fdt,
  IN UINT32      Phandle
  );

BOOLEAN
AcpiDtCompatibleContains (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Fragment
  );

BOOLEAN
AcpiDtIsCoherent (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  );

BOOLEAN
AcpiDtIsCompatible (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Compatible
  );

CONST CHAR8 *
AcpiDtCompatible (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  OUT INT32       *Length
  );

INT32
AcpiDtFindCompatible (
  IN CONST VOID   *Fdt,
  IN CONST CHAR8  *Compatible
  );

UINT64
AcpiDtReadCells (
  IN CONST UINT32  *Cell,
  IN INT32         Cells
  );

EFI_STATUS
AcpiDtResolveInterrupt (
  IN  CONST VOID    *Fdt,
  IN  INT32         Controller,
  IN  CONST UINT32  *Cells,
  IN  INT32         CellCount,
  OUT UINT32        *Gsiv,
  OUT UINT32        *DtFlags  OPTIONAL
  );

EFI_STATUS
AcpiDtGetInteger (
  IN  CONST VOID   *Fdt,
  IN  INT32        Node,
  IN  CONST CHAR8  *Name,
  OUT UINT64       *Value
  );

INT32
AcpiDtNodeByAlias (
  IN CONST VOID   *Fdt,
  IN CONST CHAR8  *Alias
  );

INT32
AcpiDtStdoutNode (
  IN  CONST VOID   *Fdt,
  OUT CONST CHAR8  **Options  OPTIONAL
  );

#endif // ACPI_DT_H_
