/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PCIE_H_
#define PCIE_H_

#include "AcpiDt.h"

#define ACPI_PCIE_MAX       8
#define PCIE_BYTES_PER_BUS  SIZE_1MB

#define PCIE_QPPX_NAME      "QPPX"
#define PCIE_QPPX_PATH      "\\_SB.QPPX"

typedef struct {
  INT32      DtNode;
  UINT32     Segment;
  UINT64     EcamBase;
  UINT32     FirstBus;
  UINT32     LastBus;
  UINT64     MemoryBase;
  UINT64     MemorySize;
  UINT64     PrefetchBase;
  UINT64     PrefetchSize;
  BOOLEAN    Coherent;
  BOOLEAN    FromFirmware;
  BOOLEAN    Powered;
} ACPI_PCIE_BRIDGE;

typedef struct _ACPI_PCIE {
  ACPI_PCIE_BRIDGE    Entries[ACPI_PCIE_MAX];
  UINTN               Count;
} ACPI_PCIE;

INT32
PcieQcppxBridge (
  IN CONST VOID  *Fdt
  );

INT32
PcieQcppxRootPort (
  IN CONST VOID  *Fdt,
  IN INT32       Bridge
  );

INT32
PcieWcnPmu (
  IN CONST VOID  *Fdt
  );

#endif // PCIE_H_
