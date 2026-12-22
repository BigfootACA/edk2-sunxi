/** @file
  Device-tree SMBIOS: built-in generator and /smbios translator.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef SMBIOS_DT_H_
#define SMBIOS_DT_H_

#include <Uefi.h>

//
// Largest table (all structures, strings and the terminator) either part
// produces.
//
#define SMBIOS_DT_LIMIT  SIZE_64KB

typedef enum {
  KindN,                    // number, one cell (or two for 8-byte fields)
  KindS,                    // string
  KindH,                    // handle: phandle or <type index>
  KindU,                    // UUID text
  KindB                     // byte array of exactly the field's width
} SMBIOS_DT_KIND;

typedef struct {
  UINT8          Type;
  UINT8          Offset;
  UINT8          Width;
  UINT8          Kind;
  UINT16         Version;   // major * 100 + minor
  CONST CHAR8    *Name;
} SMBIOS_DT_FIELD;

/**
  Generate the system's own SMBIOS structures from the running device
  tree, the CPU and SmbiosPlatformLib.

  @param[in]  Fdt   Running device tree, or NULL.
  @param[out] Data  Pool buffer: structures ending with type 127.
  @param[out] Size  Bytes in Data.
**/
EFI_STATUS
SmbiosDtGenerate (
  IN  CONST VOID  *Fdt,
  OUT UINT8       **Data,
  OUT UINTN       *Size
  );

/**
  Build the installed table from the board tree's /smbios and the generated
  structures.

  @param[in]  Dt            Board device tree.
  @param[in]  Baseline      Generated structures (ending with type 127).
  @param[in]  BaselineSize  Bytes in Baseline.
  @param[out] Data          Pool buffer with the result.
  @param[out] DataSize      Bytes in Data.
  @param[out] Version       Major, minor and docrev from /smbios/version.

  @retval EFI_NOT_FOUND  The tree has no /smbios.
**/
EFI_STATUS
SmbiosDtBuild (
  IN  CONST VOID   *Dt,
  IN  CONST UINT8  *Baseline,
  IN  UINTN        BaselineSize,
  OUT UINT8        **Data,
  OUT UINTN        *DataSize,
  OUT UINT8        Version[3]
  );

/**
  Check a table: well-formed structures, unique handles, string and handle
  references that resolve, one type 127 at the end.
**/
EFI_STATUS
SmbiosDtValidate (
  IN CONST UINT8  *Data,
  IN UINTN        Size
  );

#endif // SMBIOS_DT_H_
