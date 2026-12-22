/** @file
  The system's own SMBIOS structures, from the running device tree, the
  boot CPU and SmbiosPlatformLib. The board tree's /smbios (SmbiosDtBuild)
  starts from these; with none they are installed as they are.

  Handles: 0 BIOS, 1 system, 2 baseboard, 3 enclosure, 4 processor,
  0x10 memory array, 0x11 memory device, 0x100 + n mapped ranges,
  0x20 boot information, 0x7F end of table. Values without a source stay
  "unknown"; serial numbers and UUIDs are never made up.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/ArmLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/PcdLib.h>
#include <Library/SmbiosPlatformLib.h>

#include "SmbiosDt.h"

#define GEN_CAPACITY    SIZE_16KB
#define GEN_MAX_RANGES  16
#define GEN_MAX_STRINGS 16

typedef struct {
  UINT8    *Data;
  UINTN    Size;
} GEN_BUILDER;

typedef struct {
  CONST CHAR8    *Item[GEN_MAX_STRINGS];
  UINTN          Count;
} GEN_STRINGS;

typedef struct {
  UINT64    Base;
  UINT64    End;               // exclusive
} GEN_RANGE;

typedef struct {
  CHAR8                   Vendor[32];
  CHAR8                   Board[64];
  CHAR8                   Model[96];
  CHAR8                   SocVendor[32];
  CHAR8                   Soc[32];
  CHAR8                   ProcessorVersion[96];
  CHAR8                   FirmwareVendor[64];
  CHAR8                   FirmwareVersion[64];
  CHAR8                   FirmwareDate[16];
  UINT8                   Chassis;
  BOOLEAN                 Pci;
  UINT32                  Midr;
  UINT32                  Cpus;
  UINT32                  Enabled;
  UINT32                  MaxMhz;
  GEN_RANGE               Ranges[GEN_MAX_RANGES];
  UINTN                   RangeCount;
  UINT64                  Installed;     // whole GiB
  SMBIOS_PLATFORM_INFO    Platform;
} GEN_MACHINE;

STATIC CONST struct {
  CONST CHAR8    *Prefix;
  CONST CHAR8    *Name;
} mVendors[] = {
  { "allwinner", "Allwinner"  },
  { "arm",       "Arm"        },
  { "linux",     "Linux"      },
  { "qcom",      "Qualcomm"   },
  { "radxa",     "Radxa"      },
  { "rockchip",  "Rockchip"   },
  { "xunlong",   "Xunlong"    },
};

STATIC CONST struct {
  UINT8          Code;
  CONST CHAR8    *Name;
} mImplementers[] = {
  { 0x41, "Arm"       },
  { 0x42, "Broadcom"  },
  { 0x43, "Cavium"    },
  { 0x46, "Fujitsu"   },
  { 0x48, "HiSilicon" },
  { 0x4E, "NVIDIA"    },
  { 0x50, "Ampere"    },
  { 0x51, "Qualcomm"  },
  { 0x53, "Samsung"   },
  { 0x56, "Marvell"   },
  { 0x61, "Apple"     },
  { 0x6D, "Microsoft" },
  { 0xC0, "Ampere"    },
};

STATIC CONST struct {
  CONST CHAR8    *Name;
  UINT8          Code;
} mChassis[] = {
  { "desktop",     0x03 },
  { "laptop",      0x09 },
  { "convertible", 0x1F },
  { "server",      0x11 },
  { "tablet",      0x1E },
  { "handset",     0x0B },
  { "watch",       0x0B },
  { "embedded",    0x22 },
};

STATIC
VOID
Put16 (
  UINT8   *Record,
  UINTN   Offset,
  UINT16  Value
  )
{
  WriteUnaligned16 ((UINT16 *)(Record + Offset), Value);
}

STATIC
VOID
Put32 (
  UINT8   *Record,
  UINTN   Offset,
  UINT32  Value
  )
{
  WriteUnaligned32 ((UINT32 *)(Record + Offset), Value);
}

STATIC
VOID
Put64 (
  UINT8   *Record,
  UINTN   Offset,
  UINT64  Value
  )
{
  WriteUnaligned64 ((UINT64 *)(Record + Offset), Value);
}

/**
  Index of String in Strings (added if new); 0 for NULL or "".
**/
STATIC
UINT8
AddString (
  IN OUT GEN_STRINGS  *Strings,
  IN     CONST CHAR8  *String
  )
{
  UINTN  Index;

  if ((String == NULL) || (*String == '\0')) {
    return 0;
  }

  for (Index = 0; Index < Strings->Count; Index++) {
    if (AsciiStrCmp (Strings->Item[Index], String) == 0) {
      return (UINT8)(Index + 1);
    }
  }

  ASSERT (Strings->Count < GEN_MAX_STRINGS);
  Strings->Item[Strings->Count++] = String;
  return (UINT8)Strings->Count;
}

STATIC
EFI_STATUS
Append (
  IN OUT GEN_BUILDER  *Builder,
  IN OUT UINT8        *Record,
  IN     UINT8        Type,
  IN     UINT8        Length,
  IN     UINT16       Handle,
  IN     GEN_STRINGS  *Strings OPTIONAL
  )
{
  UINTN  Total;
  UINTN  Index;
  UINTN  Count;
  UINTN  Size;

  Count = (Strings == NULL) ? 0 : Strings->Count;
  Total = Length + 1 + ((Count == 0) ? 1 : 0);
  for (Index = 0; Index < Count; Index++) {
    Total += AsciiStrSize (Strings->Item[Index]);
  }

  if (Total > GEN_CAPACITY - Builder->Size) {
    return EFI_BUFFER_TOO_SMALL;
  }

  Record[0] = Type;
  Record[1] = Length;
  Put16 (Record, 2, Handle);
  CopyMem (Builder->Data + Builder->Size, Record, Length);
  Builder->Size += Length;
  for (Index = 0; Index < Count; Index++) {
    Size = AsciiStrSize (Strings->Item[Index]);
    CopyMem (Builder->Data + Builder->Size, Strings->Item[Index], Size);
    Builder->Size += Size;
  }

  Builder->Data[Builder->Size++] = 0;
  if (Count == 0) {
    Builder->Data[Builder->Size++] = 0;
  }

  return EFI_SUCCESS;
}

/**
  "allwinner" -> "Allwinner": known vendor prefixes by name, others with
  the first letter capitalised.
**/
STATIC
VOID
VendorName (
  IN  CONST CHAR8  *Prefix,
  IN  UINTN        Length,
  OUT CHAR8        *Name,
  IN  UINTN        NameSize
  )
{
  UINTN  Index;

  for (Index = 0; Index < ARRAY_SIZE (mVendors); Index++) {
    if ((AsciiStrLen (mVendors[Index].Prefix) == Length) &&
        (AsciiStrnCmp (mVendors[Index].Prefix, Prefix, Length) == 0))
    {
      AsciiStrCpyS (Name, NameSize, mVendors[Index].Name);
      return;
    }
  }

  if (Length >= NameSize) {
    Length = NameSize - 1;
  }

  CopyMem (Name, Prefix, Length);
  Name[Length] = '\0';
  if ((Name[0] >= 'a') && (Name[0] <= 'z')) {
    Name[0] = (CHAR8)(Name[0] - 'a' + 'A');
  }
}

/**
  Vendor, board, model and SoC from the root node: the first compatible
  names the board, the last one the SoC.
**/
STATIC
VOID
Identity (
  IN     CONST VOID   *Fdt,
  IN OUT GEN_MACHINE  *Machine
  )
{
  CONST CHAR8  *List;
  CONST CHAR8  *Last;
  CONST CHAR8  *Comma;
  CONST CHAR8  *Part;
  CONST CHAR8  *Model;
  INT32        Length;
  INT32        At;
  UINTN        Index;

  List = (Fdt == NULL) ? NULL : FdtGetProp (Fdt, 0, "compatible", &Length);
  if ((List != NULL) && (Length > 0) && (List[Length - 1] == '\0')) {
    Comma = AsciiStrStr (List, ",");
    if (Comma != NULL) {
      VendorName (List, Comma - List, Machine->Vendor, sizeof (Machine->Vendor));
      AsciiStrCpyS (Machine->Board, sizeof (Machine->Board), Comma + 1);
    } else {
      AsciiStrCpyS (Machine->Board, sizeof (Machine->Board), List);
    }

    Last = List;
    for (At = 0; At < Length; At += (INT32)AsciiStrSize (List + At)) {
      Last = List + At;
    }

    Comma = AsciiStrStr (Last, ",");
    if (Comma != NULL) {
      VendorName (Last, Comma - Last, Machine->SocVendor, sizeof (Machine->SocVendor));
      //
      // "sun60i-a733" -> "A733": the part after the last '-'.
      //
      Part = Comma + 1;
      while (AsciiStrStr (Part, "-") != NULL) {
        Part = AsciiStrStr (Part, "-") + 1;
      }

      AsciiStrCpyS (Machine->Soc, sizeof (Machine->Soc), Part);
      for (Index = 0; Machine->Soc[Index] != '\0'; Index++) {
        if ((Machine->Soc[Index] >= 'a') && (Machine->Soc[Index] <= 'z')) {
          Machine->Soc[Index] = (CHAR8)(Machine->Soc[Index] - 'a' + 'A');
        }
      }
    }
  }

  Model = (Fdt == NULL) ? NULL : FdtGetProp (Fdt, 0, "model", &Length);
  if ((Model != NULL) && (Length > 0) && (Model[Length - 1] == '\0')) {
    AsciiStrCpyS (Machine->Model, sizeof (Machine->Model), Model);
  } else {
    AsciiStrCpyS (Machine->Model, sizeof (Machine->Model), Machine->Board);
  }

  Machine->Chassis = 0x02;
  Model            = (Fdt == NULL) ? NULL : FdtGetProp (Fdt, 0, "chassis-type", &Length);
  if ((Model != NULL) && (Length > 0) && (Model[Length - 1] == '\0')) {
    for (Index = 0; Index < ARRAY_SIZE (mChassis); Index++) {
      if (AsciiStrCmp (Model, mChassis[Index].Name) == 0) {
        Machine->Chassis = mChassis[Index].Code;
      }
    }
  }

  At = (Fdt == NULL) ? -1 : FdtNodeOffsetByPropValue (Fdt, -1, "device_type", "pci", sizeof ("pci"));
  while (At >= 0) {
    if (FdtHelperIsAvailable (Fdt, At)) {
      Machine->Pci = TRUE;
      break;
    }

    At = FdtNodeOffsetByPropValue (Fdt, At, "device_type", "pci", sizeof ("pci"));
  }
}

/**
  Largest "opp-hz" in an operating-points-v2 table, in MHz.
**/
STATIC
UINT32
TableMhz (
  IN CONST VOID  *Fdt,
  IN INT32       Table
  )
{
  CONST UINT32  *Hz;
  INT32         Opp;
  INT32         Length;
  UINT64        Value;
  UINT64        Max;

  Max = 0;
  FdtForEachSubnode (Opp, Fdt, Table) {
    Hz = FdtGetProp (Fdt, Opp, "opp-hz", &Length);
    if ((Hz == NULL) || ((Length != 4) && (Length != 8))) {
      continue;
    }

    Value = Fdt32ToCpu (ReadUnaligned32 (Hz));
    if (Length == 8) {
      Value = LShiftU64 (Value, 32) | Fdt32ToCpu (ReadUnaligned32 (Hz + 1));
    }

    Max = MAX (Max, Value);
  }

  return (UINT32)DivU64x32 (Max, 1000000);
}

STATIC
VOID
Processors (
  IN     CONST VOID   *Fdt,
  IN OUT GEN_MACHINE  *Machine
  )
{
  CONST CHAR8   *Type;
  CONST UINT32  *Cell;
  CONST CHAR8   *Maker;
  INT32         Cpus;
  INT32         Node;
  INT32         Table;
  INT32         Length;
  UINT32        Mhz;
  UINTN         Index;
  UINTN         At;

  Machine->Midr = (UINT32)ArmReadMidr ();
  Cpus          = (Fdt == NULL) ? -1 : FdtPathOffset (Fdt, "/cpus");
  if (Cpus >= 0) {
    FdtForEachSubnode (Node, Fdt, Cpus) {
      Type = FdtGetProp (Fdt, Node, "device_type", &Length);
      if ((Type == NULL) || (AsciiStrCmp (Type, "cpu") != 0)) {
        continue;
      }

      Machine->Cpus++;
      if (FdtHelperIsAvailable (Fdt, Node)) {
        Machine->Enabled++;
      }

      Mhz  = 0;
      Cell = FdtGetProp (Fdt, Node, "operating-points-v2", &Length);
      if ((Cell != NULL) && (Length == 4)) {
        Table = FdtNodeOffsetByPhandle (Fdt, Fdt32ToCpu (ReadUnaligned32 (Cell)));
        if (Table >= 0) {
          Mhz = TableMhz (Fdt, Table);
        }
      }

      Cell = FdtGetProp (Fdt, Node, "clock-frequency", &Length);
      if ((Mhz == 0) && (Cell != NULL) && (Length == 4)) {
        Mhz = Fdt32ToCpu (ReadUnaligned32 (Cell)) / 1000000;
      }

      Machine->MaxMhz = MAX (Machine->MaxMhz, Mhz);
    }
  }

  if (Machine->Cpus == 0) {
    Machine->Cpus = Machine->Enabled = 1;
  }

  Maker = NULL;
  for (Index = 0; Index < ARRAY_SIZE (mImplementers); Index++) {
    if (mImplementers[Index].Code == (Machine->Midr >> 24)) {
      Maker = mImplementers[Index].Name;
    }
  }

  if (Machine->Soc[0] != '\0') {
    AsciiSPrint (
      Machine->ProcessorVersion,
      sizeof (Machine->ProcessorVersion),
      "%a%a%a",
      Machine->SocVendor,
      (Machine->SocVendor[0] != '\0') ? " " : "",
      Machine->Soc
      );
  } else {
    AsciiSPrint (
      Machine->ProcessorVersion,
      sizeof (Machine->ProcessorVersion),
      "%a processor",
      (Maker != NULL) ? Maker : "ARM64"
      );
  }

  if (Machine->MaxMhz != 0) {
    At = AsciiStrLen (Machine->ProcessorVersion);
    AsciiSPrint (
      Machine->ProcessorVersion + At,
      sizeof (Machine->ProcessorVersion) - At,
      " @ %u.%02u GHz",
      Machine->MaxMhz / 1000,
      (Machine->MaxMhz % 1000) / 10
      );
  }

  if (Machine->SocVendor[0] == '\0') {
    AsciiStrCpyS (Machine->SocVendor, sizeof (Machine->SocVendor), (Maker != NULL) ? Maker : "");
  }
}

/**
  The /memory ranges, sorted and merged; Installed is their sum rounded up
  to whole GiB (the size of the parts, not what the OS may use).
**/
STATIC
VOID
Memory (
  IN     CONST VOID   *Fdt,
  IN OUT GEN_MACHINE  *Machine
  )
{
  GEN_RANGE  *R;
  UINT64     Base;
  UINT64     Size;
  UINT64     Total;
  UINTN      Index;
  UINTN      At;

  R = Machine->Ranges;
  for (Index = 0; (Fdt != NULL) && !EFI_ERROR (FdtHelperGetMemory (Fdt, Index, &Base, &Size)); Index++) {
    if ((Size == 0) || (Base > MAX_UINT64 - Size) || (Machine->RangeCount == GEN_MAX_RANGES)) {
      continue;
    }

    for (At = 0; At < Machine->RangeCount && R[At].Base < Base; At++) {
    }

    CopyMem (&R[At + 1], &R[At], (Machine->RangeCount - At) * sizeof (*R));
    R[At].Base = Base;
    R[At].End  = Base + Size;
    Machine->RangeCount++;
  }

  for (At = 0; At + 1 < Machine->RangeCount;) {
    if (R[At + 1].Base <= R[At].End) {
      R[At].End = MAX (R[At].End, R[At + 1].End);
      CopyMem (&R[At + 1], &R[At + 2], (Machine->RangeCount - At - 2) * sizeof (*R));
      Machine->RangeCount--;
    } else {
      At++;
    }
  }

  Total = 0;
  for (At = 0; At < Machine->RangeCount; At++) {
    Total += R[At].End - R[At].Base;
  }

  Machine->Installed = (Total + SIZE_1GB - 1) & ~((UINT64)SIZE_1GB - 1);
}

/**
  "Dec  6 2026" (__DATE__) -> "12/06/2026".
**/
STATIC
VOID
BuildDate (
  OUT CHAR8  *Date,
  IN  UINTN  Size
  )
{
  STATIC CONST CHAR8  Months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
  CONST CHAR8         *Now;
  UINTN               Month;

  Now = __DATE__;
  for (Month = 0; Month < 12; Month++) {
    if (AsciiStrnCmp (Months + Month * 3, Now, 3) == 0) {
      break;
    }
  }

  AsciiSPrint (
    Date,
    Size,
    "%02u/%c%c/%a",
    Month + 1,
    (Now[4] == ' ') ? '0' : Now[4],
    Now[5],
    Now + 7
    );
}

STATIC
VOID
Firmware (
  IN OUT GEN_MACHINE  *Machine
  )
{
  CONST CHAR16  *Text;

  Text = PcdGetPtr (PcdFirmwareVendor);
  UnicodeStrToAsciiStrS (Text, Machine->FirmwareVendor, sizeof (Machine->FirmwareVendor));
  Text = PcdGetPtr (PcdFirmwareVersionString);
  UnicodeStrToAsciiStrS (Text, Machine->FirmwareVersion, sizeof (Machine->FirmwareVersion));
  Text = PcdGetPtr (PcdFirmwareReleaseDateString);
  if (*Text != L'\0') {
    UnicodeStrToAsciiStrS (Text, Machine->FirmwareDate, sizeof (Machine->FirmwareDate));
  } else {
    BuildDate (Machine->FirmwareDate, sizeof (Machine->FirmwareDate));
  }
}

STATIC
EFI_STATUS
Bios (
  IN OUT GEN_BUILDER  *Builder,
  IN     GEN_MACHINE  *Machine
  )
{
  UINT8        Record[26];
  GEN_STRINGS  Strings;
  UINT64       FdSize;
  UINT64       Characteristics;

  ZeroMem (Record, sizeof (Record));
  ZeroMem (&Strings, sizeof (Strings));
  Record[4] = AddString (&Strings, Machine->FirmwareVendor);
  Record[5] = AddString (&Strings, Machine->FirmwareVersion);
  Record[8] = AddString (&Strings, Machine->FirmwareDate);
  //
  // ROM size: 64 KiB units up to 16 MiB, then the extended field in MiB.
  //
  FdSize = FixedPcdGet32 (PcdFdSize);
  if (FdSize <= SIZE_16MB) {
    Record[9] = (UINT8)((FdSize + SIZE_64KB - 1) / SIZE_64KB - 1);
  } else {
    Record[9] = 0xFF;
    Put16 (Record, 24, (UINT16)((FdSize + SIZE_1MB - 1) / SIZE_1MB));
  }

  //
  // Upgradeable (flash), selectable boot; PCI when the tree has a host
  // bridge. Extension byte 1: ACPI (AcpiDtDxe always installs it).
  // Extension byte 2: UEFI is supported.
  //
  Characteristics = BIT11 | BIT16;
  if (Machine->Pci) {
    Characteristics |= BIT7;
  }

  Put64 (Record, 10, Characteristics);
  Record[18] = BIT0;
  Record[19] = BIT3;
  Record[20] = Record[21] = Record[22] = Record[23] = 0xFF;
  return Append (Builder, Record, 0, sizeof (Record), 0, &Strings);
}

STATIC
EFI_STATUS
SystemInformation (
  IN OUT GEN_BUILDER  *Builder,
  IN     GEN_MACHINE  *Machine
  )
{
  UINT8        Record[27];
  GEN_STRINGS  Strings;

  ZeroMem (Record, sizeof (Record));
  ZeroMem (&Strings, sizeof (Strings));
  Record[4] = AddString (&Strings, Machine->Vendor);
  Record[5] = AddString (&Strings, Machine->Model);
  Record[7] = AddString (&Strings, Machine->Platform.SerialNumber);
  if (Machine->Platform.UuidValid) {
    CopyMem (Record + 8, Machine->Platform.Uuid, 16);
  } else {
    SetMem (Record + 8, 16, 0xFF);
  }

  Record[24] = 0x06;            // power switch
  return Append (Builder, Record, 1, sizeof (Record), 1, &Strings);
}

STATIC
EFI_STATUS
Baseboard (
  IN OUT GEN_BUILDER  *Builder,
  IN     GEN_MACHINE  *Machine
  )
{
  UINT8        Record[15];
  GEN_STRINGS  Strings;

  ZeroMem (Record, sizeof (Record));
  ZeroMem (&Strings, sizeof (Strings));
  Record[4] = AddString (&Strings, Machine->Vendor);
  Record[5] = AddString (&Strings, Machine->Model);
  Record[7] = AddString (&Strings, Machine->Platform.SerialNumber);
  Record[9] = BIT0;             // hosting board
  Put16 (Record, 11, 3);        // the enclosure
  Record[13] = 0x0A;            // motherboard
  return Append (Builder, Record, 2, sizeof (Record), 2, &Strings);
}

STATIC
EFI_STATUS
Enclosure (
  IN OUT GEN_BUILDER  *Builder,
  IN     GEN_MACHINE  *Machine
  )
{
  UINT8        Record[22];
  GEN_STRINGS  Strings;

  ZeroMem (Record, sizeof (Record));
  ZeroMem (&Strings, sizeof (Strings));
  Record[4]  = AddString (&Strings, Machine->Vendor);
  Record[5]  = Machine->Chassis;
  Record[7]  = AddString (&Strings, Machine->Platform.SerialNumber);
  Record[9]  = 0x02;            // boot-up, power supply, thermal: unknown
  Record[10] = 0x02;
  Record[11] = 0x02;
  Record[12] = 0x02;            // security: unknown
  Record[20] = 3;               // contained element record length
  return Append (Builder, Record, 3, sizeof (Record), 3, &Strings);
}

STATIC
EFI_STATUS
Processor (
  IN OUT GEN_BUILDER  *Builder,
  IN     GEN_MACHINE  *Machine
  )
{
  UINT8        Record[50];
  GEN_STRINGS  Strings;
  UINT16       Characteristics;

  ZeroMem (Record, sizeof (Record));
  ZeroMem (&Strings, sizeof (Strings));
  Record[4] = AddString (&Strings, "SoC");
  Record[5] = 0x03;             // central processor
  Record[6] = 0xFE;             // see processor family 2
  Record[7] = AddString (&Strings, Machine->SocVendor);
  Put32 (Record, 8, Machine->Midr);
  Record[16] = AddString (&Strings, Machine->ProcessorVersion);
  Put16 (Record, 20, (UINT16)Machine->MaxMhz);
  Put16 (Record, 22, (UINT16)Machine->MaxMhz);
  Record[24] = 0x41;            // populated, enabled
  Record[25] = 0x06;            // no upgrade
  Put16 (Record, 26, 0xFFFF);
  Put16 (Record, 28, 0xFFFF);
  Put16 (Record, 30, 0xFFFF);
  Record[34] = AddString (&Strings, Machine->Soc);
  Record[35] = (UINT8)MIN (Machine->Cpus, 255);
  Record[36] = (UINT8)MIN (Machine->Enabled, 255);
  Record[37] = (UINT8)MIN (Machine->Cpus, 255);
  //
  // 64-bit capable, execute protection; multi-core with more than one.
  //
  Characteristics = BIT2 | BIT5;
  if (Machine->Cpus > 1) {
    Characteristics |= BIT3;
  }

  Put16 (Record, 38, Characteristics);
  Put16 (Record, 40, 0x101);    // ARMv8
  Put16 (Record, 42, (UINT16)Machine->Cpus);
  Put16 (Record, 44, (UINT16)Machine->Enabled);
  Put16 (Record, 46, (UINT16)Machine->Cpus);
  Put16 (Record, 48, (UINT16)Machine->Enabled);
  return Append (Builder, Record, 4, sizeof (Record), 4, &Strings);
}

STATIC
EFI_STATUS
MemoryArray (
  IN OUT GEN_BUILDER  *Builder,
  IN     GEN_MACHINE  *Machine
  )
{
  UINT8  Record[23];

  ZeroMem (Record, sizeof (Record));
  Record[4] = 0x03;             // system board
  Record[5] = 0x03;             // system memory
  Record[6] = 0x02;             // error correction: unknown
  Put32 (Record, 7, 0x80000000);
  Put16 (Record, 11, 0xFFFE);
  Put16 (Record, 13, 1);
  Put64 (Record, 15, Machine->Installed);
  return Append (Builder, Record, 16, sizeof (Record), 0x10, NULL);
}

STATIC
EFI_STATUS
MemoryDevice (
  IN OUT GEN_BUILDER  *Builder,
  IN     GEN_MACHINE  *Machine
  )
{
  UINT8                 Record[84];
  GEN_STRINGS           Strings;
  SMBIOS_PLATFORM_INFO  *Info;
  UINT64                Mib;

  Info = &Machine->Platform;
  Mib  = RShiftU64 (Machine->Installed, 20);
  ZeroMem (Record, sizeof (Record));
  ZeroMem (&Strings, sizeof (Strings));
  Put16 (Record, 4, 0x10);
  Put16 (Record, 6, 0xFFFE);
  Put16 (Record, 8, 0xFFFF);    // widths unknown
  Put16 (Record, 10, 0xFFFF);
  if (Mib >= 0x7FFF) {
    Put16 (Record, 12, 0x7FFF);
    Put32 (Record, 28, (UINT32)MIN (Mib, 0x7FFFFFFF));
  } else {
    Put16 (Record, 12, (UINT16)Mib);
  }

  Record[14] = (Info->MemoryType != 0) ? 0x0B : 0x02;  // row of chips / unknown
  Record[16] = AddString (&Strings, "System memory");
  Record[17] = AddString (&Strings, "Bank 0");
  Record[18] = (Info->MemoryType != 0) ? Info->MemoryType : 0x02;
  Put16 (Record, 19, (Info->MemoryType != 0) ? BIT7 : BIT2);
  Put16 (Record, 21, Info->MemorySpeed);
  Record[23] = AddString (&Strings, Info->MemoryManufacturer);
  Put16 (Record, 32, Info->MemorySpeed);
  Record[40] = 0x03;            // DRAM
  Put16 (Record, 41, BIT3);     // volatile memory
  Put64 (Record, 60, Machine->Installed);
  return Append (Builder, Record, 17, sizeof (Record), 0x11, &Strings);
}

STATIC
EFI_STATUS
MappedAddresses (
  IN OUT GEN_BUILDER  *Builder,
  IN     GEN_MACHINE  *Machine
  )
{
  UINT8       Record[31];
  UINTN       Index;
  EFI_STATUS  Status;

  for (Index = 0; Index < Machine->RangeCount; Index++) {
    ZeroMem (Record, sizeof (Record));
    Put32 (Record, 4, MAX_UINT32);
    Put32 (Record, 8, MAX_UINT32);
    Put16 (Record, 12, 0x10);
    Record[14] = 1;
    Put64 (Record, 15, Machine->Ranges[Index].Base);
    Put64 (Record, 23, Machine->Ranges[Index].End - 1);
    Status = Append (Builder, Record, 19, sizeof (Record), (UINT16)(0x100 + Index), NULL);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  return EFI_SUCCESS;
}

EFI_STATUS
SmbiosDtGenerate (
  IN  CONST VOID  *Fdt,
  OUT UINT8       **Data,
  OUT UINTN       *Size
  )
{
  GEN_BUILDER  Builder;
  GEN_MACHINE  *Machine;
  UINT8        Record[11];
  EFI_STATUS   Status;

  Builder.Size = 0;
  Builder.Data = AllocateZeroPool (GEN_CAPACITY);
  Machine      = AllocateZeroPool (sizeof (*Machine));
  if ((Builder.Data == NULL) || (Machine == NULL)) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Done;
  }

  Identity (Fdt, Machine);
  Processors (Fdt, Machine);
  Memory (Fdt, Machine);
  Firmware (Machine);
  SmbiosPlatformGetInfo (Fdt, &Machine->Platform);

  Status = Bios (&Builder, Machine);
  if (!EFI_ERROR (Status)) {
    Status = SystemInformation (&Builder, Machine);
  }

  if (!EFI_ERROR (Status)) {
    Status = Baseboard (&Builder, Machine);
  }

  if (!EFI_ERROR (Status)) {
    Status = Enclosure (&Builder, Machine);
  }

  if (!EFI_ERROR (Status)) {
    Status = Processor (&Builder, Machine);
  }

  if (!EFI_ERROR (Status)) {
    Status = MemoryArray (&Builder, Machine);
  }

  if (!EFI_ERROR (Status)) {
    Status = MemoryDevice (&Builder, Machine);
  }

  if (!EFI_ERROR (Status)) {
    Status = MappedAddresses (&Builder, Machine);
  }

  if (!EFI_ERROR (Status)) {
    ZeroMem (Record, sizeof (Record));
    Status = Append (&Builder, Record, 32, 11, 0x20, NULL);
  }

  if (!EFI_ERROR (Status)) {
    ZeroMem (Record, sizeof (Record));
    Status = Append (&Builder, Record, 127, 4, 0x7F, NULL);
  }

  if (!EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_INFO,
      "SmbiosDt: generated %a %a, %a, %u CPUs @ %u MHz, %lu MiB\n",
      Machine->Vendor,
      Machine->Model,
      Machine->ProcessorVersion,
      Machine->Cpus,
      Machine->MaxMhz,
      RShiftU64 (Machine->Installed, 20)
      ));
    *Data        = Builder.Data;
    *Size        = Builder.Size;
    Builder.Data = NULL;
  }

Done:
  if (Builder.Data != NULL) {
    FreePool (Builder.Data);
  }

  if (Machine != NULL) {
    FreePool (Machine);
  }

  return Status;
}
