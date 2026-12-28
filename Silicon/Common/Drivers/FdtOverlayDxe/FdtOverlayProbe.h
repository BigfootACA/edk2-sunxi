/** @file
  Internal types and helpers for FdtOverlayDxe hardware auto-discovery.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef FDT_OVERLAY_PROBE_H_
#define FDT_OVERLAY_PROBE_H_

#include <Uefi.h>
#ifndef FDT_OVERLAY_HOST_TEST
#include <Protocol/FdtProvider.h>
#endif

/**
  Fetch a non-empty, NUL-terminated string property from an FDT node.
  Returns NULL if the property is missing, empty, or not NUL-terminated.
**/
CONST CHAR8 *
OverlayGetPropString (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Name
  );

/**
  Check whether any NUL-terminated string in ListA appears in ListB.
**/
BOOLEAN
OverlayStringListsIntersect (
  IN CONST CHAR8  *ListA,
  IN INT32        LenA,
  IN CONST CHAR8  *ListB,
  IN INT32        LenB
  );

/**
  Check whether any NUL-terminated string in List starts with Prefix and does
  not contain ExcludeSubstring (when non-NULL).
**/
BOOLEAN
OverlayStringListHasPrefix (
  IN CONST CHAR8  *List,
  IN INT32        Len,
  IN CONST CHAR8  *Prefix,
  IN CONST CHAR8  *ExcludeSubstring OPTIONAL
  );

/**
  Match ReadBytes of I2C read data against one or more concatenated patterns in
  MatchProp with optional per-byte MaskProp. An empty/NULL MatchProp matches
  any ACKed read.
**/
BOOLEAN
OverlayMatchI2cPattern (
  IN CONST UINT8  *Data,
  IN UINTN        ReadBytes,
  IN CONST UINT8  *MatchProp OPTIONAL,
  IN UINTN        MatchLen,
  IN CONST UINT8  *MaskProp OPTIONAL,
  IN UINTN        MaskLen
  );

/**
  Check whether Token appears in Claimed[0..ClaimedCount-1].
**/
BOOLEAN
OverlayIsTokenClaimed (
  IN CONST CHAR8 *CONST  *Claimed,
  IN UINTN               ClaimedCount,
  IN CONST CHAR8         *Token
  );

/**
  Check whether any NUL-terminated string in ExclusiveList conflicts with an
  already-claimed exclusive token. When ConflictOut is non-NULL, stores the
  first conflicting token pointer.
**/
BOOLEAN
OverlayHasExclusiveConflict (
  IN  CONST CHAR8 *CONST  *Claimed,
  IN  UINTN               ClaimedCount,
  IN  CONST CHAR8         *ExclusiveList OPTIONAL,
  IN  INT32               ExclusiveLen,
  OUT CONST CHAR8         **ConflictOut OPTIONAL
  );

/**
  Append all unique non-empty NUL-terminated strings from ExclusiveList into
  Claimed[]. Returns FALSE if MaxClaimed was exceeded.
**/
BOOLEAN
OverlayRecordExclusiveTokens (
  IN OUT CONST CHAR8  **Claimed,
  IN OUT UINTN        *ClaimedCount,
  IN     UINTN        MaxClaimed,
  IN     CONST CHAR8  *ExclusiveList OPTIONAL,
  IN     INT32        ExclusiveLen
  );

/**
  Compute Allwinner TWI_CCR ((M << 3) | N) for the highest bus clock not
  exceeding TargetHz given InputHz. Falls back to the slowest divider (0x7F)
  when InputHz cannot be divided down to TargetHz.
**/
UINT32
OverlayCalcTwiCcr (
  IN UINT64  InputHz,
  IN UINT32  TargetHz
  );

#ifndef FDT_OVERLAY_HOST_TEST

//
// Probe handle for talking I2C on either an already-registered bus
// (FDT_I2C_BUS_PROTOCOL) or a temporarily-enabled Allwinner TWI controller.
//
typedef struct {
  FDT_I2C_BUS_PROTOCOL    *Bus;           // non-NULL if using existing protocol
  CONST VOID              *BaseFdt;
  CONST VOID              *Dtbo;
  INT32                   BusNode;        // node in BaseFdt
  INT32                   PinctrlSleep;   // optional sleep subnode in Dtbo
  FDT_PINCTRL_PROTOCOL    *Pinctrl;
  UINTN                   TwiBase;
  UINT32                  TwiCcr;
  BOOLEAN                 Temporary;      // TRUE if we brought up a disabled bus
} OVERLAY_PROBE_I2C;

/**
  Resolve a label name in BaseFdt's /__symbols__ node to a node offset.
**/
INT32
OverlayResolveSymbol (
  IN CONST VOID   *BaseFdt,
  IN CONST CHAR8  *Symbol
  );

/**
  Open an I2C bus for probing. If a FDT_I2C_BUS_PROTOCOL is already installed
  for the bus node, uses it directly; otherwise temporarily brings up the TWI
  controller using the probe node's optional i2c-supply and i2c-pinctrl.
**/
EFI_STATUS
OverlayProbeI2cOpen (
  IN  CONST VOID         *BaseFdt,
  IN  CONST VOID         *Dtbo,
  IN  INT32              ProbeNode,
  OUT OVERLAY_PROBE_I2C  *Ctx
  );

/**
  Perform an I2C write-then-read (or write-only / read-only) transfer on Ctx.
**/
EFI_STATUS
OverlayProbeI2cTransfer (
  IN  OVERLAY_PROBE_I2C  *Ctx,
  IN  UINT16             Address,
  IN  CONST UINT8        *WriteBuffer OPTIONAL,
  IN  UINTN              WriteLength,
  OUT UINT8              *ReadBuffer OPTIONAL,
  IN  UINTN              ReadLength
  );

/**
  Close the probe I2C handle. When KeepClocks is FALSE and the bus was brought
  up temporarily, restores sleep pinctrl and gates clocks/resets back down.
  When KeepClocks is TRUE (overlay matched), disables BUS_EN cleanly so
  SunxiTwiDxe can initialize the newly enabled bus fresh with overlay settings.
**/
VOID
OverlayProbeI2cClose (
  IN OUT OVERLAY_PROBE_I2C  *Ctx,
  IN     BOOLEAN            KeepClocks
  );

#endif // FDT_OVERLAY_HOST_TEST

#endif // FDT_OVERLAY_PROBE_H_
