/** @file
  Internal types and helpers for FdtOverlayDxe hardware auto-discovery.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef FDT_OVERLAY_PROBE_H_
#define FDT_OVERLAY_PROBE_H_

#include <Uefi.h>
#include <Protocol/FdtProvider.h>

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

#endif // FDT_OVERLAY_PROBE_H_
