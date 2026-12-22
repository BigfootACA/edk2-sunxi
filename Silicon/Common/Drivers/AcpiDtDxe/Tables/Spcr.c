/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "AcpiTablesDxe.h"
#include <IndustryStandard/SerialPortConsoleRedirectionTable.h>

STATIC
UINT8
SpcrBaudRateCode (
  IN UINT32  BaudRate
  )
{
  switch (BaudRate) {
    case 9600:   return EFI_ACPI_SERIAL_PORT_CONSOLE_REDIRECTION_TABLE_BAUD_RATE_9600;
    case 19200:  return EFI_ACPI_SERIAL_PORT_CONSOLE_REDIRECTION_TABLE_BAUD_RATE_19200;
    case 57600:  return EFI_ACPI_SERIAL_PORT_CONSOLE_REDIRECTION_TABLE_BAUD_RATE_57600;
    case 115200: return EFI_ACPI_SERIAL_PORT_CONSOLE_REDIRECTION_TABLE_BAUD_RATE_115200;
    default:     return 0;
  }
}

EFI_STATUS
EFIAPI
GenerateSpcr (
  IN  CONST ACPI_CONTEXT           *Context,
  OUT EFI_ACPI_DESCRIPTION_HEADER  **Table
  )
{
  EFI_ACPI_SERIAL_PORT_CONSOLE_REDIRECTION_TABLE *Spcr;
  CONST SERIAL_CONSOLE *Console;
  SERIAL_LINE Line;
  if (!Context->HasConsole) return EFI_UNSUPPORTED;
  Console = &Context->Console;
  if (!SerialParseOptions (Console->Options, &Line))
    DEBUG ((
      DEBUG_WARN,
      "%a: stdout-path asks for \"%a\", which SPCR cannot describe; leaving the line as it is\n",
      __func__, Console->Options
    ));
  if (!(Spcr = AllocateZeroPool (sizeof (*Spcr)))) return EFI_OUT_OF_RESOURCES;
  AcpiInitHeader (
    &Spcr->Header,
    EFI_ACPI_6_5_SERIAL_PORT_CONSOLE_REDIRECTION_TABLE_SIGNATURE,
    sizeof (*Spcr),
    EFI_ACPI_SERIAL_PORT_CONSOLE_REDIRECTION_TABLE_REVISION,
    ACPI_CREATOR_ID_INTL
  );
  Spcr->InterfaceType = (UINT8)Console->Type;
  Spcr->BaseAddress.AddressSpaceId    = EFI_ACPI_6_5_SYSTEM_MEMORY;
  Spcr->BaseAddress.RegisterBitWidth  = 32;
  Spcr->BaseAddress.RegisterBitOffset = 0;
  Spcr->BaseAddress.AccessSize        = EFI_ACPI_6_5_DWORD;
  Spcr->BaseAddress.Address           = Console->BaseAddress;
  Spcr->InterruptType         = EFI_ACPI_SERIAL_PORT_CONSOLE_REDIRECTION_TABLE_INTERRUPT_TYPE_GIC;
  Spcr->Irq                   = 0;
  Spcr->GlobalSystemInterrupt = Console->Gsiv;
  if (!Console->HasInterrupt)
    DEBUG ((DEBUG_WARN, "%a: the console declares no interrupt\n", __func__));
  Spcr->BaudRate    = SpcrBaudRateCode (Line.BaudRate);
  Spcr->Parity      = EFI_ACPI_SERIAL_PORT_CONSOLE_REDIRECTION_TABLE_PARITY_NO_PARITY;
  Spcr->StopBits    = EFI_ACPI_SERIAL_PORT_CONSOLE_REDIRECTION_TABLE_STOP_BITS_1;
  Spcr->FlowControl = Line.RtsCtsFlowControl ? EFI_ACPI_SERIAL_PORT_CONSOLE_REDIRECTION_TABLE_FLOW_CONTROL_RTS_CTS : 0;
  Spcr->TerminalType = EFI_ACPI_SERIAL_PORT_CONSOLE_REDIRECTION_TABLE_TERMINAL_TYPE_ANSI;
  Spcr->PciDeviceId  = 0xFFFF;
  Spcr->PciVendorId  = 0xFFFF;
  *Table = &Spcr->Header;
  return EFI_SUCCESS;
}
