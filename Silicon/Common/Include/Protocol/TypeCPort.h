/** @file
  State of a USB Type-C port, published by the port controller driver for
  the USB controller wired to it.

  Found like the other device tree providers (FdtProvider.h): the USB
  controller node links to the port controller through an OF graph
  ("port" / "endpoint" / "remote-endpoint"); the port controller installs
  this protocol with Header.Phandle set to its own endpoint node, which is
  the controller endpoint's "remote-endpoint".

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef TYPEC_PORT_H_
#define TYPEC_PORT_H_

#include <Protocol/FdtProvider.h>

#define TYPEC_PORT_PROTOCOL_GUID \
  { 0x348212a0, 0x4a7e, 0x4fe6, { 0xbf, 0x03, 0x0f, 0xe5, 0xb3, 0xe6, 0x8a, 0xda } }

typedef struct _TYPEC_PORT_PROTOCOL TYPEC_PORT_PROTOCOL;

typedef enum {
  TypeCRoleNone,                  // nothing attached
  TypeCRoleHost,                  // we are DFP: USB host, VBUS sourced by us
  TypeCRoleDevice                 // we are UFP: USB device, VBUS from the partner
} TYPEC_DATA_ROLE;

typedef enum {
  TypeCOrientationNone,
  TypeCOrientationNormal,         // CC1 is the active CC line
  TypeCOrientationReverse         // CC2: plug flipped
} TYPEC_ORIENTATION;

typedef struct {
  TYPEC_DATA_ROLE      Role;
  TYPEC_ORIENTATION    Orientation;
  UINT32               Generation;      // bumped on every attach / detach
} TYPEC_PORT_STATE;

typedef
EFI_STATUS
(EFIAPI *TYPEC_PORT_GET_STATE)(
  IN  TYPEC_PORT_PROTOCOL  *This,
  OUT TYPEC_PORT_STATE     *State
  );

struct _TYPEC_PORT_PROTOCOL {
  FDT_PROVIDER_HEADER     Header;
  TYPEC_PORT_GET_STATE    GetState;
};

extern EFI_GUID  gTypeCPortProtocolGuid;

#endif // TYPEC_PORT_H_
