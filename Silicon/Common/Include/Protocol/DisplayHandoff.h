/** @file
  Display handoff: what the firmware display driver actually programmed, for
  the ACPI generator to pass on to an OS display driver that takes over the
  running scan-out (vendor neutral).

  Installed by the display driver on its GOP handle once the output runs.
  Every value is the live one of this boot, never a table default.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef DISPLAY_HANDOFF_H_
#define DISPLAY_HANDOFF_H_

#define DISPLAY_HANDOFF_PROTOCOL_GUID \
  { 0x6a3f9c21, 0x84d2, 0x4b57, { 0x9e, 0x1a, 0x3c, 0x5d, 0x72, 0xb8, 0x0f, 0x44 } }

//
// Revision 2 appends ReferenceClockHz and Capabilities. A consumer must accept
// revision 1 (no fields after Vic) and read the appended fields only when
// Revision >= 2: the producer (in the firmware volume) and the consumer
// (AcpiDtDxe, may be loaded from removable media) are updated separately.
//
#define DISPLAY_HANDOFF_REVISION     2
#define DISPLAY_HANDOFF_REVISION_V1  1

//
// Flags
//
#define DISPLAY_HANDOFF_HSYNC_POSITIVE  BIT0
#define DISPLAY_HANDOFF_VSYNC_POSITIVE  BIT1

//
// Capabilities (revision 2): what the producer guarantees about the live
// pipeline after ExitBootServices.
//
// MODESET: the producer owns every block of the active pipeline exclusively,
//   keeps their clocks, resets, rails and routing as programmed, and never
//   touches them after ExitBootServices; an OS driver may reprogram the mode
//   inside those blocks. ReferenceClockHz is the measured board reference of
//   the pixel-clock PLL.
// DDC: the display controller's own DDC master is initialized for polled
//   standard-mode transfers (its interrupt outputs muted, the GIC line never
//   enabled), with HPD readable in the controller.
//
#define DISPLAY_HANDOFF_CAP_MODESET  BIT0
#define DISPLAY_HANDOFF_CAP_DDC      BIT1

typedef struct {
  UINT32                  Revision;           // DISPLAY_HANDOFF_REVISION
  EFI_PHYSICAL_ADDRESS    FrameBufferBase;    // scanned out after ExitBootServices
  UINT64                  ReservedBytes;      // whole EfiReservedMemoryType allocation
  UINT32                  PitchBytes;
  UINT32                  BytesPerPixel;      // 4: memory order B, G, R, X
  UINT64                  PixelClockHz;
  UINT32                  HActive;
  UINT32                  HFrontPorch;
  UINT32                  HSync;
  UINT32                  HBackPorch;
  UINT32                  VActive;
  UINT32                  VFrontPorch;
  UINT32                  VSync;
  UINT32                  VBackPorch;
  UINT32                  Flags;              // DISPLAY_HANDOFF_*; progressive only
  UINT32                  Vic;                // CEA VIC, 0 if none
  // Revision 2
  UINT64                  ReferenceClockHz;   // measured reference of the pixel-clock PLL, 0 if unknown
  UINT32                  Capabilities;       // DISPLAY_HANDOFF_CAP_*
} DISPLAY_HANDOFF_PROTOCOL;

extern EFI_GUID  gDisplayHandoffProtocolGuid;

#endif // DISPLAY_HANDOFF_H_
