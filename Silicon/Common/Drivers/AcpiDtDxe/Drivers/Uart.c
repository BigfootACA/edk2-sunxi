/** @file
  The console UART: SPCR and DBG2 describe it, and the DSDT carries it as a
  device for the OS's own driver.

  16550-compatible ports with 32-bit registers (DesignWare APB UART and the
  Allwinner ports built on it): interface type 0x12, the register block in a
  Generic Address Structure with DWORD access.

  Ported from the QcomPkg AcpiTablesDxe DT-to-ACPI generator.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "AcpiTablesDxe.h"
#include "AcpiDt.h"
#include "Dsdt.h"

//
// DBG2 / SPCR interface type: 16550 compatible, registers described by a
// Generic Address Structure.
//
#define SERIAL_TYPE_16550_GAS  0x12

#define SERIAL_FIRST_PORT_ALIAS  "serial0"

#define UART_DEVICE_NAME  "UAR0"

//
// The console carries only the ID Linux's 8250_dw binds for a DesignWare
// UART with 32-bit registers (reg-shift 2, reg-io-width 4). It is never
// given a Windows function-driver ID (windows-sunxi's RADXA120 for
// sunxi_uart / SerCx2): Windows owns it through SPCR / DBG2 alone, and a
// SerCx2 driver must not attach to it. Other ports are published by
// SunxiUart.c.
//
#define UART_HID_DW_APB  "HISI0031"

STATIC CONST struct {
  CONST CHAR8    *Compatible;
  UINT16         Type;
} mSerialKinds[] = {
  { "allwinner,uart-v100", SERIAL_TYPE_16550_GAS },
  { "snps,dw-apb-uart",    SERIAL_TYPE_16550_GAS },
};

STATIC
BOOLEAN
SerialKindOf (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  OUT UINT16      *Type
  )
{
  UINTN Index;

  if (Node < 0) return FALSE;
  for (Index = 0; Index < ARRAY_SIZE (mSerialKinds); Index++) {
    if (AcpiDtIsCompatible (Fdt, Node, mSerialKinds[Index].Compatible)) {
      *Type = mSerialKinds[Index].Type;
      return TRUE;
    }
  }

  return FALSE;
}

//
// The port /chosen/stdout-path names, else the one aliased serial0.
//
EFI_STATUS
SerialFindConsole (
  IN  CONST VOID      *Fdt,
  OUT SERIAL_CONSOLE  *Console
  )
{
  CONST CHAR8 *Options;
  EFI_STATUS Status;
  UINT16 Type;
  INT32 Node = AcpiDtStdoutNode (Fdt, &Options);

  if (!SerialKindOf (Fdt, Node, &Type)) {
    if (Node >= 0)
      DEBUG ((
        DEBUG_WARN,
        "%a: stdout-path names %a, which is not a serial port this driver knows\n",
        __func__, fdt_get_name (Fdt, Node, NULL)
      ));
    Options = NULL;
    Node = AcpiDtNodeByAlias (Fdt, SERIAL_FIRST_PORT_ALIAS);
    if (!SerialKindOf (Fdt, Node, &Type)) return EFI_NOT_FOUND;
  }

  ZeroMem (Console, sizeof (*Console));
  Status = AcpiDtGetReg (Fdt, Node, 0, &Console->BaseAddress, &Console->AddressSize);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a has no reg: %r\n", __func__, fdt_get_name (Fdt, Node, NULL), Status));
    return Status;
  }

  Console->Node = Node;
  Console->Options = Options;
  Console->Type = Type;
  Console->HasInterrupt = !EFI_ERROR (AcpiDtGetInterrupt (Fdt, Node, 0, &Console->Gsiv, NULL));
  DEBUG ((
    DEBUG_INFO,
    "%a: %a, type 0x%02x, 0x%lx size 0x%lx, GSIV %u\n",
    __func__, fdt_get_name (Fdt, Node, NULL), Console->Type,
    Console->BaseAddress, Console->AddressSize, Console->Gsiv
  ));
  return EFI_SUCCESS;
}

//
// "115200n8[r]": the baud rate, and whether RTS/CTS is on.
//
BOOLEAN
SerialParseOptions (
  IN  CONST CHAR8  *Options,
  OUT SERIAL_LINE  *Line
  )
{
  ZeroMem (Line, sizeof (*Line));
  if (!Options) return TRUE;
  while ((*Options >= '0') && (*Options <= '9')) {
    Line->BaudRate = (Line->BaudRate * 10) + (UINT32)(*Options - '0');
    Options++;
  }

  if (*Options == '\0') return TRUE;
  if (*Options != 'n') {
    ZeroMem (Line, sizeof (*Line));
    return FALSE;
  }

  Options++;
  while ((*Options >= '0') && (*Options <= '9')) Options++;
  if (*Options == 'r') {
    Line->RtsCtsFlowControl = TRUE;
    Options++;
  }

  if (*Options != '\0') {
    ZeroMem (Line, sizeof (*Line));
    return FALSE;
  }

  return TRUE;
}

//
// _DSD for 8250_dw: the register layout the tree leaves implicit for the
// Allwinner ports (reg-shift 2, reg-io-width 4), then the tree's own.
//
STATIC
VOID
UartAddProperties (
  IN OUT AML_BUFFER  *Device,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node
  )
{
  AML_BUFFER Extra, Pair;
  UINTN Count = 0;

  AmlBufferInit (&Extra);
  if (!fdt_getprop (Fdt, Node, "reg-shift", NULL)) {
    AmlBufferInit (&Pair);
    AmlGenString (&Pair, "reg-shift");
    AmlGenInteger (&Pair, 2);
    AmlGenPackage (&Extra, 2, &Pair);
    AmlBufferFree (&Pair);
    Count++;
  } else if (DsdtAddCellsProperty (&Extra, Fdt, Node, "reg-shift")) {
    Count++;
  }

  if (!fdt_getprop (Fdt, Node, "reg-io-width", NULL)) {
    AmlBufferInit (&Pair);
    AmlGenString (&Pair, "reg-io-width");
    AmlGenInteger (&Pair, 4);
    AmlGenPackage (&Extra, 2, &Pair);
    AmlBufferFree (&Pair);
    Count++;
  } else if (DsdtAddCellsProperty (&Extra, Fdt, Node, "reg-io-width")) {
    Count++;
  }

  DsdtAddDevicePropertiesEx (Device, Fdt, Node, &Extra, Count);
  AmlBufferFree (&Extra);
}

STATIC
VOID
UartAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER Device, Resources;
  UINT32 Gsiv;
  CONST SERIAL_CONSOLE *Console = &Context->Console;

  if (!Context->HasConsole || (Node != Console->Node)) return;
  if (!Console->HasInterrupt) {
    DEBUG ((DEBUG_WARN, "%a: the console declares no interrupt\n", __func__));
    return;
  }

  if ((Console->BaseAddress > MAX_UINT32) || (Console->AddressSize > MAX_UINT32)) {
    DEBUG ((
      DEBUG_ERROR,
      "%a: 0x%lx+0x%lx does not fit a 32-bit descriptor\n",
      __func__, Console->BaseAddress, Console->AddressSize
    ));
    return;
  }

  Gsiv = Console->Gsiv;
  AmlBufferInit (&Resources);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)Console->BaseAddress, (UINT32)Console->AddressSize);
  AmlGenRdInterrupt (&Resources, AML_RD_INT_CONSUMER, &Gsiv, 1);
  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", UART_HID_DW_APB);
  AmlGenNameInteger (&Device, "_UID", 0);
  DsdtAddCoherency (&Device, Context->Fdt, Console->Node);
  AmlGenCurrentResources (&Device, &Resources);
  UartAddProperties (&Device, Context->Fdt, Console->Node);
  DsdtAddTreePath (&Device, Context->Fdt, Console->Node);
  AmlGenDevice (Scope, UART_DEVICE_NAME, &Device);
  AcpiNamespaceRecord (Context->Namespace, Console->Node, DSDT_SYSTEM_BUS, UART_DEVICE_NAME);
  DEBUG ((
    DEBUG_INFO,
    "%a: %a at 0x%lx size 0x%lx, GSIV %u\n",
    __func__, UART_DEVICE_NAME, Console->BaseAddress, Console->AddressSize, Gsiv
  ));
  AmlBufferFree (&Resources);
  AmlBufferFree (&Device);
}

STATIC
VOID
UartEnd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     UINTN               Count
  )
{
  DBG2_PORT Port;
  CONST SERIAL_CONSOLE *Console = &Context->Console;

  if (!Context->HasConsole || !Context->Dbg2) return;
  ZeroMem (&Port, sizeof (Port));
  Port.Type        = EFI_ACPI_DBG2_PORT_TYPE_SERIAL;
  Port.Subtype     = Console->Type;
  Port.WindowCount = 1;
  Port.Base[0]     = Console->BaseAddress;
  Port.Size[0]     = (UINT32)Console->AddressSize;
  Port.Name        = AcpiNamespaceLookup (Context->Namespace, Console->Node);
  if (!Port.Name) Port.Name = DBG2_NO_NAMESPACE_OBJECT;
  AcpiDbg2Record (Context->Dbg2, &Port);
}

STATIC CONST CHAR8 *CONST  mUartCompatible[] = {
  "allwinner,uart-v100",
  "snps,dw-apb-uart",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverUart = {
  .Name       = "console UART",
  .Compatible = mUartCompatible,
  .Add        = UartAdd,
  .End        = UartEnd
};
