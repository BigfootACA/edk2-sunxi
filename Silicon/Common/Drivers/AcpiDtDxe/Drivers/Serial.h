/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef SERIAL_H_
#define SERIAL_H_

#include "AcpiDt.h"

typedef struct {
  INT32          Node;
  CONST CHAR8    *Options;
  UINT16         Type;
  UINT64         BaseAddress;
  UINT64         AddressSize;
  UINT32         Gsiv;
  BOOLEAN        HasInterrupt;
} SERIAL_CONSOLE;

typedef struct {
  UINT32     BaudRate;
  BOOLEAN    RtsCtsFlowControl;
} SERIAL_LINE;

EFI_STATUS
SerialFindConsole (
  IN  CONST VOID      *Fdt,
  OUT SERIAL_CONSOLE  *Console
  );

BOOLEAN
SerialParseOptions (
  IN  CONST CHAR8  *Options,
  OUT SERIAL_LINE  *Line
  );

#endif // SERIAL_H_
