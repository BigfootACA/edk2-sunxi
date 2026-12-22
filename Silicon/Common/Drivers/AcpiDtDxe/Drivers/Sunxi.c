/** @file
  Shared _DSD pieces of the devices described for windows-sunxi drivers.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "Sunxi.h"

VOID
SunxiDsdAddInteger (
  IN OUT AML_BUFFER   *Extra,
  IN OUT UINTN        *Count,
  IN     CONST CHAR8  *Name,
  IN     UINT64       Value
  )
{
  AML_BUFFER Pair;

  AmlBufferInit (&Pair);
  AmlGenString (&Pair, Name);
  AmlGenInteger (&Pair, Value);
  AmlGenPackage (Extra, 2, &Pair);
  AmlBufferFree (&Pair);
  (*Count)++;
}

VOID
SunxiDsdAddString (
  IN OUT AML_BUFFER   *Extra,
  IN OUT UINTN        *Count,
  IN     CONST CHAR8  *Name,
  IN     CONST CHAR8  *Value
  )
{
  AML_BUFFER Pair;

  AmlBufferInit (&Pair);
  AmlGenString (&Pair, Name);
  AmlGenString (&Pair, Value);
  AmlGenPackage (Extra, 2, &Pair);
  AmlBufferFree (&Pair);
  (*Count)++;
}

VOID
SunxiDsdAddPackage (
  IN OUT AML_BUFFER        *Extra,
  IN OUT UINTN             *Count,
  IN     CONST CHAR8       *Name,
  IN     CONST AML_BUFFER  *Elements,
  IN     UINTN             ElementCount
  )
{
  AML_BUFFER Pair, List;

  AmlBufferInit (&List);
  AmlGenPackage (&List, ElementCount, Elements);
  AmlBufferInit (&Pair);
  AmlGenString (&Pair, Name);
  AmlBufferAppendBuffer (&Pair, &List);
  AmlBufferFree (&List);
  AmlGenPackage (Extra, 2, &Pair);
  AmlBufferFree (&Pair);
  (*Count)++;
}

//
// The SoC family from the root compatible: the first "<vendor>,sunNNiwM..."
// entry, cut after the "iwM" digits ("arm,sun60iw2p1" -> "sun60iw2").
//
STATIC
BOOLEAN
SunxiSocName (
  IN  CONST VOID  *Fdt,
  OUT CHAR8       *Name,
  IN  UINTN       Size
  )
{
  CONST CHAR8 *List, *Entry, *Comma, *Iw;
  INT32 Length, Used;
  UINTN Len;

  List = fdt_getprop (Fdt, fdt_path_offset (Fdt, "/"), "compatible", &Length);
  if (List == NULL) return FALSE;
  for (Used = 0; Used < Length; Used += (INT32)AsciiStrLen (List + Used) + 1) {
    Entry = List + Used;
    Comma = AsciiStrStr (Entry, ",");
    if ((Comma == NULL) || (AsciiStrnCmp (Comma + 1, "sun", 3) != 0)) continue;
    Iw = AsciiStrStr (Comma + 1, "iw");
    if (Iw == NULL) continue;
    Iw += 2;
    while ((*Iw >= '0') && (*Iw <= '9')) Iw++;
    Len = (UINTN)(Iw - (Comma + 1));
    if ((Len + 1) > Size) return FALSE;
    CopyMem (Name, Comma + 1, Len);
    Name[Len] = '\0';
    return TRUE;
  }

  return FALSE;
}

BOOLEAN
SunxiIsSoc (
  IN CONST VOID  *Fdt
  )
{
  CHAR8 Name[16];

  return SunxiSocName (Fdt, Name, sizeof (Name));
}

VOID
SunxiAddDeviceProperties (
  IN OUT AML_BUFFER        *Device,
  IN     CONST CHAR8       *Compatible,
  IN     CONST AML_BUFFER  *Extra,
  IN     UINTN             ExtraCount
  )
{
  AML_BUFFER Names, Properties, Elements, Value;
  UINTN Count = 0;

  AmlBufferInit (&Properties);
  if (Compatible != NULL) {
    AmlBufferInit (&Names);
    AmlGenString (&Names, Compatible);
    SunxiDsdAddPackage (&Properties, &Count, "compatible", &Names, 1);
    AmlBufferFree (&Names);
  }
  if ((Extra != NULL) && (ExtraCount != 0)) {
    AmlBufferAppendBuffer (&Properties, Extra);
    Count += ExtraCount;
  }
  AmlBufferInit (&Elements);
  AmlGenUuid (&Elements, SUNXI_DSD_UUID);
  AmlGenPackage (&Elements, Count, &Properties);
  AmlBufferFree (&Properties);
  AmlBufferInit (&Value);
  AmlGenPackage (&Value, 2, &Elements);
  AmlBufferFree (&Elements);
  AmlGenNameBuffer (Device, "_DSD", &Value);
  AmlBufferFree (&Value);
}

VOID
SunxiDsdAddCommon (
  IN OUT AML_BUFFER  *Extra,
  IN OUT UINTN       *Count,
  IN     CONST VOID  *Fdt
  )
{
  CHAR8 Soc[24];

  SunxiDsdAddInteger (Extra, Count, "sunxi,acpi-interface", SUNXI_ACPI_INTERFACE_VERSION);
  if (SunxiSocName (Fdt, Soc, sizeof (Soc))) {
    SunxiDsdAddString (Extra, Count, "sunxi,soc", Soc);
  }
}
