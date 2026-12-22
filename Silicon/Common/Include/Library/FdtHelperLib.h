/** @file
  Vendor-neutral helpers on top of FdtLib.

  FdtClientProtocol and OvmfPkg's helpers assume 2/2 address/size cells and
  ignore "ranges". These helpers honour #address-cells/#size-cells of the
  parent bus and translate addresses through every "ranges" up to the root,
  so they work for both vendor (2/2 cells) and mainline (1/1 cells) trees.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef FDT_HELPER_LIB_H_
#define FDT_HELPER_LIB_H_

#include <Uefi/UefiBaseType.h>

/**
  Find the next enabled node whose "compatible" matches any entry of a
  NULL-terminated list.

  @param[in]  Fdt          Device tree blob.
  @param[in]  StartOffset  Offset to start after; -1 to search from the root.
  @param[in]  CompatList   NULL-terminated list of compatible strings.
  @param[out] MatchIndex   Optional index into CompatList of the match.

  @return Node offset (>= 0), or a negative value when nothing matches.
**/
INT32
EFIAPI
FdtHelperFindCompatible (
  IN  CONST VOID          *Fdt,
  IN  INT32               StartOffset,
  IN  CONST CHAR8 *CONST  *CompatList,
  OUT UINTN               *MatchIndex OPTIONAL
  );

/**
  @return TRUE if the node has no "status" or its status is "okay"/"ok".
**/
BOOLEAN
EFIAPI
FdtHelperIsAvailable (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  );

/**
  Translate a bus address of a child of Bus into a CPU physical address,
  walking every "ranges" property up to the root.

  @param[in]      Fdt      Device tree blob.
  @param[in]      Bus      Node whose children use Address.
  @param[in, out] Address  Address to translate.

  @retval EFI_SUCCESS       Translated.
  @retval EFI_NOT_FOUND     Some bus lacks "ranges" or no range covers it.
  @retval EFI_UNSUPPORTED   More than 2 address cells (e.g. PCI).
**/
EFI_STATUS
EFIAPI
FdtHelperTranslateAddress (
  IN     CONST VOID  *Fdt,
  IN     INT32       Bus,
  IN OUT UINT64      *Address
  );

/**
  Read entry Index of the "reg" property, translated to a CPU address.
**/
EFI_STATUS
EFIAPI
FdtHelperGetReg (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  IN  UINTN       Index,
  OUT UINT64      *Base,
  OUT UINT64      *Size OPTIONAL
  );

/**
  Read a single big-endian u32 property.
**/
EFI_STATUS
EFIAPI
FdtHelperGetU32 (
  IN  CONST VOID   *Fdt,
  IN  INT32        Node,
  IN  CONST CHAR8  *Name,
  OUT UINT32       *Value
  );

/**
  Resolve an absolute path or an alias name (first Length characters).

  @return Node offset, or a negative value.
**/
INT32
EFIAPI
FdtHelperResolvePath (
  IN CONST VOID   *Fdt,
  IN CONST CHAR8  *PathOrAlias,
  IN UINTN        Length
  );

/**
  Locate the console UART: /chosen/stdout-path (or linux,stdout-path),
  options after ':' ignored; falls back to the "serial0" alias.

  @return Node offset, or a negative value.
**/
INT32
EFIAPI
FdtHelperGetStdoutNode (
  IN CONST VOID  *Fdt
  );

/**
  Return the Index'th memory range described by device_type = "memory" nodes.
**/
EFI_STATUS
EFIAPI
FdtHelperGetMemory (
  IN  CONST VOID  *Fdt,
  IN  UINTN       Index,
  OUT UINT64      *Base,
  OUT UINT64      *Size
  );

/**
  Decode entry Index of a 3-cell GIC style "interrupts" property.

  @param[out] Type    0 = SPI, 1 = PPI.
  @param[out] Number  Interrupt number within its type (DT numbering).
  @param[out] Flags   Trigger flags cell.
**/
EFI_STATUS
EFIAPI
FdtHelperGetGicInterrupt (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  IN  UINTN       Index,
  OUT UINT32      *Type,
  OUT UINT32      *Number,
  OUT UINT32      *Flags OPTIONAL
  );

/**
  Return the device tree published through gFdtHobGuid, or NULL.
**/
VOID *
EFIAPI
FdtHelperGetHobFdt (
  VOID
  );

/**
  Whether Node is the device a /chosen property picks by phandle (e.g. the
  one port of a kind the firmware serves). Every node is when /chosen has
  no such property.
**/
BOOLEAN
EFIAPI
FdtHelperIsChosenDevice (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Property
  );

#endif // FDT_HELPER_LIB_H_
