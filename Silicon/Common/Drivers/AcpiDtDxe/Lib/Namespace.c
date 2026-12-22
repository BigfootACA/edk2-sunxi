/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "AcpiTablesDxe.h"
#include "Namespace.h"

#define ACPI_NAMESPACE_GROW  16

VOID
AcpiNamespaceInit (
  OUT ACPI_NAMESPACE  *Namespace
  )
{
  Namespace->Entries = NULL;
  Namespace->Count = 0;
  Namespace->Capacity = 0;
}

VOID
AcpiNamespaceFree (
  IN OUT ACPI_NAMESPACE  *Namespace
  )
{
  if (Namespace->Entries) FreePool (Namespace->Entries);
  AcpiNamespaceInit (Namespace);
}

//
// A name segment is four characters, padded with underscores, and the OS
// compares the full path as a plain string - IORT's device name is matched
// with strcmp against what acpi_get_name reports, so "\_SB.UFS0" never
// matches the "\_SB_.UFS0" the interpreter hands back.
//
STATIC
VOID
NamespaceAppendPath (
  IN OUT CHAR8        *Path,
  IN     UINTN        Size,
  IN     CONST CHAR8  *Source
  )
{
  CHAR8 Segment[ACPI_NAME_SEGMENT_LENGTH + 1];
  UINTN Used;
  while ((*Source == '\\') || (*Source == '^')) {
    Segment[0] = *Source++;
    Segment[1] = '\0';
    AsciiStrCatS (Path, Size, Segment);
  }
  for (;;) {
    for (Used = 0; (Used < ACPI_NAME_SEGMENT_LENGTH) && Source[Used] && (Source[Used] != '.'); Used++)
      Segment[Used] = Source[Used];
    if (Used == 0) return;
    while (Used < ACPI_NAME_SEGMENT_LENGTH) Segment[Used++] = '_';
    Segment[ACPI_NAME_SEGMENT_LENGTH] = '\0';
    AsciiStrCatS (Path, Size, Segment);
    while (*Source && (*Source != '.')) Source++;
    if (*Source != '.') return;
    Source++;
    AsciiStrCatS (Path, Size, ".");
  }
}

STATIC
EFI_STATUS
NamespaceAdd (
  IN OUT ACPI_NAMESPACE  *Namespace,
  IN     INT32           Node,
  IN     CONST CHAR8     *Scope,
  IN     CONST CHAR8     *Name,
  IN     BOOLEAN         Pad
  )
{
  ACPI_NAMESPACE_ENTRY *Entries, *Entry;
  UINTN Capacity;
  UINTN Length = AsciiStrLen (Scope) + 1 + AsciiStrLen (Name) + 1;
  if (Length > ACPI_NAMESPACE_PATH_MAX) {
    DEBUG ((DEBUG_ERROR, "%a: %a.%a is too long a path\n", __func__, Scope, Name));
    return EFI_BUFFER_TOO_SMALL;
  }
  if (Namespace->Count == Namespace->Capacity) {
    Capacity = Namespace->Capacity + ACPI_NAMESPACE_GROW;
    if (!(Entries = AllocateZeroPool (Capacity * sizeof (*Entries)))) return EFI_OUT_OF_RESOURCES;
    if (Namespace->Entries) {
      CopyMem (Entries, Namespace->Entries, Namespace->Count * sizeof (*Entries));
      FreePool (Namespace->Entries);
    }
    Namespace->Entries = Entries;
    Namespace->Capacity = Capacity;
  }
  Entry = &Namespace->Entries[Namespace->Count];
  Entry->Node = Node;
  Entry->Path[0] = '\0';
  if (Pad) {
    NamespaceAppendPath (Entry->Path, ACPI_NAMESPACE_PATH_MAX, Scope);
    AsciiStrCatS (Entry->Path, ACPI_NAMESPACE_PATH_MAX, ".");
    NamespaceAppendPath (Entry->Path, ACPI_NAMESPACE_PATH_MAX, Name);
  } else {
    AsciiStrCatS (Entry->Path, ACPI_NAMESPACE_PATH_MAX, Scope);
    AsciiStrCatS (Entry->Path, ACPI_NAMESPACE_PATH_MAX, ".");
    AsciiStrCatS (Entry->Path, ACPI_NAMESPACE_PATH_MAX, Name);
  }
  Namespace->Count++;
  return EFI_SUCCESS;
}

EFI_STATUS
AcpiNamespaceRecord (
  IN OUT ACPI_NAMESPACE  *Namespace,
  IN     INT32           Node,
  IN     CONST CHAR8     *Scope,
  IN     CONST CHAR8     *Name
  )
{
  return NamespaceAdd (Namespace, Node, Scope, Name, TRUE);
}

EFI_STATUS
AcpiNamespaceRecordVerbatim (
  IN OUT ACPI_NAMESPACE  *Namespace,
  IN     INT32           Node,
  IN     CONST CHAR8     *Scope,
  IN     CONST CHAR8     *Name
  )
{
  return NamespaceAdd (Namespace, Node, Scope, Name, FALSE);
}

CONST CHAR8 *
AcpiNamespaceLookup (
  IN CONST ACPI_NAMESPACE  *Namespace,
  IN INT32                 Node
  )
{
  UINTN Index;
  for (Index = 0; Index < Namespace->Count; Index++)
    if (Namespace->Entries[Index].Node == Node) return Namespace->Entries[Index].Path;
  return NULL;
}
