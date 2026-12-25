/** @file
  Device tree resource provider protocols (clocks, resets, regulators,
  pinctrl, GPIO, power domains, PHYs). A provider is tagged with its
  node's phandle; a reference resolves to the provider of the referenced
  node or of its nearest ancestor (so pinctrl group nodes work). Specifier
  cells pass through unchanged. Consumers go through FdtDeviceLib.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef FDT_PROVIDER_H_
#define FDT_PROVIDER_H_

#include <Uefi/UefiBaseType.h>

#define FDT_PROVIDER_REVISION  0x00010000

#define FDT_CLOCK_PROTOCOL_GUID \
  { 0x17b3f121, 0x1c9b, 0x41d0, { 0x8e, 0xe9, 0x4b, 0x0e, 0xc6, 0xb2, 0xfa, 0xe1 } }
#define FDT_RESET_PROTOCOL_GUID \
  { 0x46dc63e6, 0x49cc, 0x4b07, { 0x8d, 0x84, 0x03, 0x92, 0x4b, 0x32, 0xb7, 0xc5 } }
#define FDT_REGULATOR_PROTOCOL_GUID \
  { 0xd024c52c, 0xd0e0, 0x4b0d, { 0xb9, 0x12, 0x31, 0xa5, 0x15, 0xd0, 0x5b, 0xbd } }
#define FDT_PINCTRL_PROTOCOL_GUID \
  { 0xc39f067f, 0x8ebe, 0x4836, { 0xac, 0x54, 0xbb, 0x0b, 0x16, 0x2f, 0xa3, 0x8c } }
#define FDT_GPIO_PROTOCOL_GUID \
  { 0xdce4d70e, 0xf82c, 0x4216, { 0xb8, 0x01, 0x5f, 0xe1, 0x25, 0x1f, 0x67, 0x88 } }
#define FDT_POWER_DOMAIN_PROTOCOL_GUID \
  { 0x1a75d81b, 0x8adf, 0x4eff, { 0x96, 0x5d, 0xf6, 0x49, 0xfb, 0x10, 0x2c, 0x05 } }
#define FDT_PHY_PROTOCOL_GUID \
  { 0x2bd1e929, 0x1536, 0x4600, { 0x9f, 0x64, 0x61, 0x51, 0x1d, 0x79, 0x9f, 0x11 } }

//
// Common head of every provider protocol.
//
typedef struct {
  UINT32    Revision;     // FDT_PROVIDER_REVISION
  UINT32    Phandle;      // node served (itself or ancestor of referenced node)
} FDT_PROVIDER_HEADER;

//
// Clocks: "clocks = <&provider cells...>", "assigned-clocks".
//
typedef struct _FDT_CLOCK_PROTOCOL FDT_CLOCK_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *FDT_CLOCK_ENABLE)(
  IN FDT_CLOCK_PROTOCOL  *This,
  IN CONST UINT32        *Cells,      // CPU-endian specifier cells
  IN UINT32              CellCount,
  IN BOOLEAN             Enable
  );

typedef
EFI_STATUS
(EFIAPI *FDT_CLOCK_GET_RATE)(
  IN  FDT_CLOCK_PROTOCOL  *This,
  IN  CONST UINT32        *Cells,
  IN  UINT32              CellCount,
  OUT UINT64              *Rate
  );

typedef
EFI_STATUS
(EFIAPI *FDT_CLOCK_SET_RATE)(
  IN FDT_CLOCK_PROTOCOL  *This,
  IN CONST UINT32        *Cells,
  IN UINT32              CellCount,
  IN UINT64              Rate          // closest rate not above is chosen
  );

struct _FDT_CLOCK_PROTOCOL {
  FDT_PROVIDER_HEADER    Header;
  FDT_CLOCK_ENABLE       Enable;
  FDT_CLOCK_GET_RATE     GetRate;
  FDT_CLOCK_SET_RATE     SetRate;
};

//
// Resets: "resets = <&provider cells...>".
//
typedef struct _FDT_RESET_PROTOCOL FDT_RESET_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *FDT_RESET_SET)(
  IN FDT_RESET_PROTOCOL  *This,
  IN CONST UINT32        *Cells,
  IN UINT32              CellCount,
  IN BOOLEAN             Assert
  );

struct _FDT_RESET_PROTOCOL {
  FDT_PROVIDER_HEADER    Header;
  FDT_RESET_SET          Set;
};

//
// Regulators: "<name>-supply = <&regulator>". One instance per regulator
// node; there are no specifier cells.
//
typedef struct _FDT_REGULATOR_PROTOCOL FDT_REGULATOR_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *FDT_REGULATOR_ENABLE)(
  IN FDT_REGULATOR_PROTOCOL  *This,
  IN BOOLEAN                 Enable
  );

typedef
EFI_STATUS
(EFIAPI *FDT_REGULATOR_SET_VOLTAGE)(
  IN FDT_REGULATOR_PROTOCOL  *This,
  IN UINT32                  MicroVolts
  );

typedef
EFI_STATUS
(EFIAPI *FDT_REGULATOR_GET_VOLTAGE)(
  IN  FDT_REGULATOR_PROTOCOL  *This,
  OUT UINT32                  *MicroVolts
  );

struct _FDT_REGULATOR_PROTOCOL {
  FDT_PROVIDER_HEADER          Header;
  FDT_REGULATOR_ENABLE         Enable;
  FDT_REGULATOR_SET_VOLTAGE    SetVoltage;
  FDT_REGULATOR_GET_VOLTAGE    GetVoltage;
};

//
// Pin control: "pinctrl-N = <&group ...>". Apply configures one group node
// from the provider's FDT; ApplyNode configures a group node from an
// arbitrary FDT blob (e.g. a pre-apply .dtbo probe node).
//
typedef struct _FDT_PINCTRL_PROTOCOL FDT_PINCTRL_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *FDT_PINCTRL_APPLY)(
  IN FDT_PINCTRL_PROTOCOL  *This,
  IN UINT32                GroupPhandle
  );

typedef
EFI_STATUS
(EFIAPI *FDT_PINCTRL_APPLY_NODE)(
  IN FDT_PINCTRL_PROTOCOL  *This,
  IN CONST VOID            *Fdt,
  IN INT32                 Node
  );

struct _FDT_PINCTRL_PROTOCOL {
  FDT_PROVIDER_HEADER       Header;
  FDT_PINCTRL_APPLY         Apply;
  FDT_PINCTRL_APPLY_NODE    ApplyNode;
};

//
// GPIO: "<name>-gpios = <&provider cells...>". The last cell carries the
// standard GPIO flags (GPIO_ACTIVE_LOW...); the provider applies them, so
// Value is the logical (asserted = TRUE) level.
//
typedef struct _FDT_GPIO_PROTOCOL FDT_GPIO_PROTOCOL;

typedef enum {
  FdtGpioInput,
  FdtGpioOutput
} FDT_GPIO_DIRECTION;

typedef
EFI_STATUS
(EFIAPI *FDT_GPIO_SET_DIRECTION)(
  IN FDT_GPIO_PROTOCOL   *This,
  IN CONST UINT32        *Cells,
  IN UINT32              CellCount,
  IN FDT_GPIO_DIRECTION  Direction,
  IN BOOLEAN             Value         // initial value for outputs
  );

typedef
EFI_STATUS
(EFIAPI *FDT_GPIO_GET)(
  IN  FDT_GPIO_PROTOCOL  *This,
  IN  CONST UINT32       *Cells,
  IN  UINT32             CellCount,
  OUT BOOLEAN            *Value
  );

typedef
EFI_STATUS
(EFIAPI *FDT_GPIO_SET)(
  IN FDT_GPIO_PROTOCOL  *This,
  IN CONST UINT32       *Cells,
  IN UINT32             CellCount,
  IN BOOLEAN            Value
  );

struct _FDT_GPIO_PROTOCOL {
  FDT_PROVIDER_HEADER       Header;
  FDT_GPIO_SET_DIRECTION    SetDirection;
  FDT_GPIO_GET              Get;
  FDT_GPIO_SET              Set;
};

//
// Power domains: "power-domains = <&provider cells...>".
//
typedef struct _FDT_POWER_DOMAIN_PROTOCOL FDT_POWER_DOMAIN_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *FDT_POWER_DOMAIN_SET)(
  IN FDT_POWER_DOMAIN_PROTOCOL  *This,
  IN CONST UINT32               *Cells,
  IN UINT32                     CellCount,
  IN BOOLEAN                    On
  );

struct _FDT_POWER_DOMAIN_PROTOCOL {
  FDT_PROVIDER_HEADER     Header;
  FDT_POWER_DOMAIN_SET    Set;
};

//
// PHYs: "phys = <&phy cells...>", "phy-names". A provider may serve several
// PHY child nodes (e.g. lanes of a SerDes), so the referenced phandle is
// passed along.
//
typedef struct _FDT_PHY_PROTOCOL FDT_PHY_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *FDT_PHY_POWER)(
  IN FDT_PHY_PROTOCOL  *This,
  IN UINT32            PhyPhandle,     // referenced node (may be a child)
  IN CONST UINT32      *Cells,
  IN UINT32            CellCount,
  IN BOOLEAN           On             // On: init + power on; Off: power off
  );

//
// Mode of a PHY with several (e.g. Type-C plug orientation dependent)
// configurations. Applied from the next Power (TRUE); a powered PHY is
// re-initialised.
//
#define FDT_PHY_MODE_TYPEC_REVERSE  BIT0     // plug flipped (CC2 active)
#define FDT_PHY_MODE_USB_HOST       BIT1     // OTG PHY: host controller side, ID low
#define FDT_PHY_MODE_USB_DEVICE     BIT2     // OTG PHY: peripheral controller side, ID high

typedef
EFI_STATUS
(EFIAPI *FDT_PHY_SET_MODE)(
  IN FDT_PHY_PROTOCOL  *This,
  IN UINT32            PhyPhandle,
  IN CONST UINT32      *Cells,
  IN UINT32            CellCount,
  IN UINT32            Mode            // FDT_PHY_MODE_*
  );

struct _FDT_PHY_PROTOCOL {
  FDT_PROVIDER_HEADER    Header;
  FDT_PHY_POWER          Power;
  FDT_PHY_SET_MODE       SetMode;      // optional (NULL)
};

//
// I2C buses: a device node is a child of its bus node. Bus nodes are often
// not referenced by phandle, so the bus is identified by its node path
// (Header.Phandle may be 0).
//
#define FDT_I2C_BUS_PROTOCOL_GUID \
  { 0x58c1b30d, 0x0658, 0x4851, { 0xbf, 0xa3, 0xbb, 0xcf, 0xfe, 0x0c, 0x1b, 0x75 } }

typedef struct _FDT_I2C_BUS_PROTOCOL FDT_I2C_BUS_PROTOCOL;

/**
  Write WriteLength bytes, then (repeated start) read ReadLength bytes from
  the 7-bit Address. Either length may be 0.
**/
typedef
EFI_STATUS
(EFIAPI *FDT_I2C_TRANSFER)(
  IN  FDT_I2C_BUS_PROTOCOL  *This,
  IN  UINT16                Address,
  IN  CONST UINT8           *WriteBuffer OPTIONAL,
  IN  UINTN                 WriteLength,
  OUT UINT8                 *ReadBuffer OPTIONAL,
  IN  UINTN                 ReadLength
  );

struct _FDT_I2C_BUS_PROTOCOL {
  FDT_PROVIDER_HEADER    Header;
  CONST CHAR8            *Path;        // bus node path
  FDT_I2C_TRANSFER       Transfer;
};

extern EFI_GUID  gFdtI2cBusProtocolGuid;
extern EFI_GUID  gFdtClockProtocolGuid;
extern EFI_GUID  gFdtResetProtocolGuid;
extern EFI_GUID  gFdtRegulatorProtocolGuid;
extern EFI_GUID  gFdtPinctrlProtocolGuid;
extern EFI_GUID  gFdtGpioProtocolGuid;
extern EFI_GUID  gFdtPowerDomainProtocolGuid;
extern EFI_GUID  gFdtPhyProtocolGuid;

#endif // FDT_PROVIDER_H_
