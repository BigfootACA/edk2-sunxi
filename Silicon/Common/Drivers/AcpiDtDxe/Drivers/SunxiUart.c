/** @file
  Allwinner UARTs other than the console (\_SB.UARn, RADXA120) for
  sunxi_uart (SerCx2). The console stays with SPCR / DBG2. PIO only: the
  tree's DMA channels are placeholders.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/FdtDeviceLib.h>
#include <Library/IoLib.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>
#include "AcpiDriver.h"
#include "Sunxi.h"

#define UART_HID           "RADXA120"
#define UART_DEFAULT_FIFO  64

//
// sunxi_pep D-state profiles (DEV2 entry with F-state count 1; windows-sunxi
// sunxi_pep parser.c GateProfiles "uartN-bus-clock"): the port's own
// UARTn_BGR_REG in its first clock provider, bus gate bit 0, reset bit 16
// (A733: UART1 at CCU +0xE04). sunxi_pep clears only the bus gate, and only
// while the port is in Dx; the port's registers survive. PEP0 claims the
// word as an exclusive Memory32Fixed and UARn depends on PEP0.
//
#define UART_BUS_GATE  BIT0
#define UART_RESET     BIT16

typedef struct {
  INT32     Alias;
  UINT32    Bgr;
  INT32     Node;                   // -2: not decided yet, -1: not managed
  UINT32    Gate;
} UART_PEP_PROFILE;

STATIC UART_PEP_PROFILE  mUartPep[] = {
  { 1, 0xE04, -2, 0 },
};

STATIC INT32 UartAliasIndex (IN CONST VOID *Fdt, IN INT32 Node);

//
// Decide once whether a port can be handed to the PEP; PEP0 and UARn both
// ask, in either order. What the firmware cannot see (other writers of the
// BGR word) is asserted for every board this firmware is built for.
//
STATIC
INT32
UartPepDecide (
  IN     CONST ACPI_CONTEXT  *Context,
  IN OUT UART_PEP_PROFILE    *Profile
  )
{
  CONST VOID *Fdt = Context->Fdt;
  CONST UINT32 *Clocks;
  UINT64 CcuBase, CcuSize;
  UINT32 Gate;
  INT32 Node, Ccu, Length;

  for (Node = FdtNodeOffsetByCompatible (Fdt, -1, "allwinner,uart-v100"); Node >= 0;
       Node = FdtNodeOffsetByCompatible (Fdt, Node, "allwinner,uart-v100")) {
    if (AcpiDtIsEnabled (Fdt, Node) && (UartAliasIndex (Fdt, Node) == Profile->Alias)) break;
  }
  if (Node < 0) {
    DEBUG ((DEBUG_WARN, "%a: no enabled serial%d; not in DEV2\n", __func__, Profile->Alias));
    return -1;
  }
  if (Context->HasConsole && (Node == Context->Console.Node)) {
    DEBUG ((DEBUG_WARN, "%a: serial%d is the console; not in DEV2\n", __func__, Profile->Alias));
    return -1;
  }
  Clocks = fdt_getprop (Fdt, Node, "clocks", &Length);
  Ccu = (Clocks != NULL) && (Length >= (INT32)sizeof (UINT32)) ? AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (Clocks[0])) : -1;
  if ((Ccu < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, Ccu, 0, &CcuBase, &CcuSize)) || (CcuSize < Profile->Bgr + 4) ||
      (CcuBase + Profile->Bgr > MAX_UINT32)) {
    DEBUG ((DEBUG_WARN, "%a: serial%d clock controller unknown; not in DEV2\n", __func__, Profile->Alias));
    return -1;
  }
  // The same clock / reset hand-off SunxiUartAdd does (idempotent).
  if (EFI_ERROR (FdtDeviceEnableClocks (Fdt, Node, TRUE)) || EFI_ERROR (FdtDeviceSetResets (Fdt, Node, FALSE))) {
    DEBUG ((DEBUG_WARN, "%a: serial%d clocks / reset unavailable; not in DEV2\n", __func__, Profile->Alias));
    return -1;
  }
  Profile->Gate = (UINT32)CcuBase + Profile->Bgr;
  Gate          = MmioRead32 (Profile->Gate);
  if ((Gate & (UART_BUS_GATE | UART_RESET)) != (UART_BUS_GATE | UART_RESET)) {
    DEBUG ((DEBUG_WARN, "%a: CCU 0x%08x = 0x%08x: serial%d bus gate off or in reset; not in DEV2\n", __func__, Profile->Gate, Gate, Profile->Alias));
    return -1;
  }
  DEBUG ((DEBUG_INFO, "%a: serial%d (%a) D-state gated by PEP0: CCU 0x%08x = 0x%08x\n", __func__, Profile->Alias,
    fdt_get_name (Fdt, Node, NULL), Profile->Gate, Gate));
  return Node;
}

STATIC
UART_PEP_PROFILE *
UartPepProfile (
  IN CONST ACPI_CONTEXT  *Context,
  IN UINTN               Index
  )
{
  if (Index >= ARRAY_SIZE (mUartPep)) return NULL;
  if (mUartPep[Index].Node == -2) mUartPep[Index].Node = UartPepDecide (Context, &mUartPep[Index]);
  return &mUartPep[Index];
}

BOOLEAN
SunxiUartPepProfile (
  IN  CONST ACPI_CONTEXT  *Context,
  IN  UINTN               Index,
  OUT UINT32              *Alias,
  OUT UINT32              *GateAddress
  )
{
  UART_PEP_PROFILE *Profile = UartPepProfile (Context, Index);

  if (Profile == NULL) return FALSE;
  *Alias       = (UINT32)Profile->Alias;
  *GateAddress = (Profile->Node >= 0) ? Profile->Gate : 0;
  return TRUE;
}

STATIC
BOOLEAN
UartPepManaged (
  IN CONST ACPI_CONTEXT  *Context,
  IN INT32               Node
  )
{
  UART_PEP_PROFILE *Profile;
  UINTN Index;

  for (Index = 0; (Profile = UartPepProfile (Context, Index)) != NULL; Index++) {
    if ((Profile->Node >= 0) && (Profile->Node == Node)) return TRUE;
  }
  return FALSE;
}

//
// The port's "serialN" alias number (namespace and _UID follow it), or -1.
//
STATIC
INT32
UartAliasIndex (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  CHAR8 Alias[12];
  INT32 Number;

  for (Number = 0; Number < 16; Number++) {
    AsciiSPrint (Alias, sizeof (Alias), "serial%d", Number);
    if (AcpiDtNodeByAlias (Fdt, Alias) == Node) return Number;
  }
  return -1;
}

STATIC
VOID
SunxiUartAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER Device, Resources, Extra;
  CONST VOID *Fdt = Context->Fdt;
  CHAR8 Name[5];
  UINT64 Base, Size, Fifo, ClockHz;
  UINT32 Gsiv;
  INT32 Alias;
  UINTN Count = 0;
  BOOLEAN RtsCts;
  EFI_STATUS Status;

  //
  // A node goes to the first driver that matches it, and this one is listed
  // ahead of the generic console UART: hand the console back to it (SPCR /
  // DBG2 and its HISI0031 device).
  //
  if (Context->HasConsole && (Node == Context->Console.Node)) {
    gAcpiDriverUart.Add (Scope, Context, Node, Index);
    return;
  }
  Alias = UartAliasIndex (Fdt, Node);
  if (Alias < 0) {
    DEBUG ((DEBUG_WARN, "%a: %a has no serialN alias; not published\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return;
  }
  if (!DsdtDeviceName (Name, "UAR", "UA", (UINTN)Alias)) return;
  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) || (Base > MAX_UINT32) || (Size > MAX_UINT32) ||
      EFI_ERROR (AcpiDtGetInterrupt (Fdt, Node, 0, &Gsiv, NULL))) {
    DEBUG ((DEBUG_WARN, "%a: %a: registers / interrupt cannot be described; not published\n", __func__, Name));
    return;
  }

  Status = FdtDeviceEnableClocks (Fdt, Node, TRUE);
  if (!EFI_ERROR (Status)) Status = FdtDeviceSetResets (Fdt, Node, FALSE);
  if (!EFI_ERROR (Status)) Status = FdtDeviceGetClockRate (Fdt, Node, NULL, &ClockHz);
  if (!EFI_ERROR (Status) && (ClockHz == 0)) Status = EFI_NOT_READY;
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a clock / reset: %r; not published\n", __func__, Name, Status));
    return;
  }
  if (EFI_ERROR (FdtDeviceSetPinctrlState (Fdt, Node, "default"))) {
    DEBUG ((DEBUG_ERROR, "%a: %a: no default pinmux; not published\n", __func__, Name));
    return;
  }
  if (EFI_ERROR (AcpiDtGetInteger (Fdt, Node, "sunxi,uart-fifosize", &Fifo)) || (Fifo == 0)) Fifo = UART_DEFAULT_FIFO;
  RtsCts = (fdt_getprop (Fdt, Node, "uart-has-rtscts", NULL) != NULL);

  AmlBufferInit (&Resources);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)Base, (UINT32)Size);
  AmlGenRdInterrupt (&Resources, AML_RD_INT_CONSUMER, &Gsiv, 1);

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,sercx2-owned", 1);
  SunxiDsdAddInteger (&Extra, &Count, "reg-shift", 2);
  SunxiDsdAddInteger (&Extra, &Count, "reg-io-width", 4);
  SunxiDsdAddInteger (&Extra, &Count, "fifo-size", Fifo);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,input-clock-hz", ClockHz);
  SunxiDsdAddInteger (&Extra, &Count, "uart-has-rtscts", RtsCts ? 1 : 0);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", UART_HID);
  AmlGenNameInteger (&Device, "_UID", (UINT64)Alias);
  AmlGenCurrentResources (&Device, &Resources);
  if (UartPepManaged (Context, Node)) DsdtAddDependency (&Device, "\\_SB.PEP0");
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, Name, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, Name);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a) at 0x%lx, GSIV %u, %lu Hz, FIFO %lu, RTS/CTS %a\n", __func__, Name, UART_HID,
    fdt_get_name (Fdt, Node, NULL), Base, Gsiv, ClockHz, Fifo, RtsCts ? "yes" : "no"));
  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mSunxiUartCompatible[] = {
  "allwinner,uart-v100",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiUart = {
  .Name       = "sunxi UART",
  .Compatible = mSunxiUartCompatible,
  .Add        = SunxiUartAdd
};
