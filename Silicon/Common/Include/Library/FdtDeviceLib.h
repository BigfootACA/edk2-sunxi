/** @file
  Consumer side of the device tree provider protocols (FdtProvider.h).

  A driver for a DT node calls FdtDeviceWhenReady() from its entry point;
  once every provider the node refers to is installed, the callback runs
  and typically calls FdtDeviceEnable() and then brings the block up.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef FDT_DEVICE_LIB_H_
#define FDT_DEVICE_LIB_H_

#include <Uefi/UefiBaseType.h>
#include <Protocol/FdtProvider.h>

typedef
VOID
(EFIAPI *FDT_DEVICE_READY_CALLBACK)(
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN VOID        *Context
  );

/**
  Run Callback once every provider referenced by Node ("clocks",
  "assigned-clocks", "resets", "power-domains", "phys", "pinctrl-N",
  "*-supply", "*-gpios") is installed. Runs it at once if they all are.

  @retval EFI_SUCCESS  Callback ran or is scheduled.
**/
EFI_STATUS
EFIAPI
FdtDeviceWhenReady (
  IN CONST VOID                 *Fdt,
  IN INT32                      Node,
  IN FDT_DEVICE_READY_CALLBACK  Callback,
  IN VOID                       *Context
  );

/**
  Standard power-up of a node, in this order:
  pinctrl "default" → every "*-supply" → "power-domains" →
  "assigned-clock-rates" → "clocks" → deassert "resets".
**/
EFI_STATUS
EFIAPI
FdtDeviceEnable (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  );

/**
  Apply the pinctrl state named StateName ("default", "sleep", ...).
  @retval EFI_NOT_FOUND  The node has no such state.
**/
EFI_STATUS
EFIAPI
FdtDeviceSetPinctrlState (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *StateName
  );

/**
  @param[in]  Supply     Supply name without "-supply" ("vmmc").
  @param[out] Regulator  Optional: the provider, for later voltage changes.
**/
EFI_STATUS
EFIAPI
FdtDeviceGetSupply (
  IN  CONST VOID              *Fdt,
  IN  INT32                   Node,
  IN  CONST CHAR8             *Supply,
  OUT FDT_REGULATOR_PROTOCOL  **Regulator
  );

EFI_STATUS
EFIAPI
FdtDeviceEnableClocks (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN BOOLEAN     Enable
  );

/**
  @param[in] ClockName  Entry of "clock-names"; NULL for the first clock.
**/
EFI_STATUS
EFIAPI
FdtDeviceGetClockRate (
  IN  CONST VOID   *Fdt,
  IN  INT32        Node,
  IN  CONST CHAR8  *ClockName OPTIONAL,
  OUT UINT64       *Rate
  );

EFI_STATUS
EFIAPI
FdtDeviceSetClockRate (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *ClockName OPTIONAL,
  IN UINT64       Rate
  );

/**
  Enable/disable one clock, by its "clock-names" entry.
**/
EFI_STATUS
EFIAPI
FdtDeviceEnableClock (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *ClockName,
  IN BOOLEAN      Enable
  );

/**
  Assert/de-assert one reset, by its "reset-names" entry.
**/
EFI_STATUS
EFIAPI
FdtDeviceSetReset (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *ResetName,
  IN BOOLEAN      Assert
  );

EFI_STATUS
EFIAPI
FdtDeviceSetResets (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN BOOLEAN     Assert
  );

EFI_STATUS
EFIAPI
FdtDeviceSetPowerDomains (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN BOOLEAN     On
  );

/**
  @param[in] PhyName  Entry of "phy-names"; NULL for every PHY.
**/
EFI_STATUS
EFIAPI
FdtDevicePhyPower (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *PhyName OPTIONAL,
  IN BOOLEAN      On
  );

/**
  Set the mode (FDT_PHY_MODE_*) of the PHY(s), e.g. the Type-C orientation.
  @param[in] PhyName  Entry of "phy-names"; NULL for every PHY.
  @retval EFI_UNSUPPORTED  The provider has no modes.
**/
EFI_STATUS
EFIAPI
FdtDevicePhySetMode (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *PhyName OPTIONAL,
  IN UINT32       Mode
  );

#define FDT_DEVICE_MAX_CELLS  4

typedef struct {
  FDT_GPIO_PROTOCOL    *Provider;
  UINT32               Cells[FDT_DEVICE_MAX_CELLS];
  UINT32               CellCount;
} FDT_DEVICE_GPIO;

/**
  @param[in] Name   GPIO name without "-gpios" ("cd", "reset"); NULL for
                    the unnamed "gpios" / legacy "gpio" property.
                    Also the property named Name itself (vendor style
                    "usb_id_gpio").
  @param[in] Index  Entry of the list.
**/
EFI_STATUS
EFIAPI
FdtDeviceGetGpio (
  IN  CONST VOID       *Fdt,
  IN  INT32            Node,
  IN  CONST CHAR8      *Name,
  IN  UINTN            Index,
  OUT FDT_DEVICE_GPIO  *Gpio
  );

/**
  Find the provider of Guid serving Phandle (the node itself or an
  ancestor). Returns NULL if none is installed.
**/
VOID *
EFIAPI
FdtDeviceFindProvider (
  IN CONST VOID      *Fdt,
  IN CONST EFI_GUID  *Guid,
  IN UINT32          Phandle
  );

/**
  @return The "phandle" of Node, or 0.
**/
UINT32
EFIAPI
FdtDeviceGetPhandle (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  );

/**
  @return Index of Name in the string list property ListName, or -1.
**/
INT32
EFIAPI
FdtDeviceStringIndex (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *ListName,
  IN CONST CHAR8  *Name
  );

#endif // FDT_DEVICE_LIB_H_
