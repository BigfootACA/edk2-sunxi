/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NAMESPACE_H_
#define NAMESPACE_H_

#include <Uefi.h>

#define ACPI_NAMESPACE_PATH_MAX     32
#define ACPI_NAME_SEGMENT_LENGTH    4

typedef struct {
  INT32    Node;
  CHAR8    Path[ACPI_NAMESPACE_PATH_MAX];
} ACPI_NAMESPACE_ENTRY;

typedef struct {
  ACPI_NAMESPACE_ENTRY    *Entries;
  UINTN                   Count;
  UINTN                   Capacity;
} ACPI_NAMESPACE;

VOID
AcpiNamespaceInit (
  OUT ACPI_NAMESPACE  *Namespace
  );

VOID
AcpiNamespaceFree (
  IN OUT ACPI_NAMESPACE  *Namespace
  );

EFI_STATUS
AcpiNamespaceRecord (
  IN OUT ACPI_NAMESPACE  *Namespace,
  IN     INT32           Node,
  IN     CONST CHAR8     *Scope,
  IN     CONST CHAR8     *Name
  );

EFI_STATUS
AcpiNamespaceRecordVerbatim (
  IN OUT ACPI_NAMESPACE  *Namespace,
  IN     INT32           Node,
  IN     CONST CHAR8     *Scope,
  IN     CONST CHAR8     *Name
  );

CONST CHAR8 *
AcpiNamespaceLookup (
  IN CONST ACPI_NAMESPACE  *Namespace,
  IN INT32                 Node
  );

#endif // NAMESPACE_H_
