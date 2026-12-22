/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef DBG2_H_
#define DBG2_H_

#include "AcpiTablesDxe.h"
#include <IndustryStandard/DebugPort2Table.h>

#define DBG2_INFO_SIZE  sizeof (EFI_ACPI_DBG2_DEBUG_DEVICE_INFORMATION_STRUCT)
ACPI_VERIFY (DBG2_INFO_SIZE == 22, mDbg2InfoSizeIs22);

#define DBG2_BASE_OFFSET(RegCount)  DBG2_INFO_SIZE
#define DBG2_SIZE_OFFSET(RegCount)  (DBG2_INFO_SIZE + (RegCount) * sizeof (EFI_ACPI_6_5_GENERIC_ADDRESS_STRUCTURE))
#define DBG2_NAME_OFFSET(RegCount)  (DBG2_SIZE_OFFSET (RegCount) + (RegCount) * sizeof (UINT32))
#define DBG2_ENTRY_SIZE(RegCount, NameSize)  (DBG2_NAME_OFFSET (RegCount) + (NameSize))

#define DBG2_NO_NAMESPACE_OBJECT  "."
#define DBG2_MAX_WINDOWS  2

typedef struct {
  UINT16         Type;
  UINT16         Subtype;
  UINTN          WindowCount;
  UINT64         Base[DBG2_MAX_WINDOWS];
  UINT32         Size[DBG2_MAX_WINDOWS];
  CONST CHAR8    *Name;
  CONST VOID     *OemData;  // Must remain valid until GenerateDbg2 completes.
  UINT16         OemDataSize;
} DBG2_PORT;

#define DBG2_MAX_PORTS  8

typedef struct _ACPI_DBG2_PORTS {
  DBG2_PORT    Entries[DBG2_MAX_PORTS];
  CHAR8        Names[DBG2_MAX_PORTS][ACPI_NAMESPACE_PATH_MAX];
  UINTN        Count;
} ACPI_DBG2_PORTS;

VOID
AcpiDbg2Record (
  IN OUT ACPI_DBG2_PORTS  *Ports,
  IN     CONST DBG2_PORT  *Port
  );

#endif // DBG2_H_
