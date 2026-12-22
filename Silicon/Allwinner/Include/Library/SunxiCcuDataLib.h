/** @file
  Per-SoC clock/reset tables consumed by SunxiCcuDxe.

  Clock and reset IDs are the ones of the SoC's dt-bindings headers, so a
  "clocks = <&ccu CLK_X>" specifier indexes these tables directly. IDs at
  or above SUNXI_CLK_PRIVATE are never referenced from the DT; tables use
  them for parents that live in another CCU.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef SUNXI_CCU_DATA_LIB_H_
#define SUNXI_CCU_DATA_LIB_H_

#include <Uefi/UefiBaseType.h>

#define SUNXI_CLK_PRIVATE  0x10000
#define SUNXI_CLK_OSC24M   0xFFFF0001    // DCXO / sys24M / pll-ref
#define SUNXI_CLK_OSC32K   0xFFFF0002
#define SUNXI_CLK_IOSC     0xFFFF0003    // internal RC, rate unknown
#define SUNXI_CLK_NONE     0xFFFFFFFF

typedef enum {
  SunxiClkFixed,      // Rate
  SunxiClkGate,       // Gate (| Key); rate of Parent
  SunxiClkMod,        // optional Gate, mux over Parents, linear M and N dividers
  SunxiClkPllOut      // output of an N/M1 PLL at Reg (OSC24M * N / M1), divided by
                      // the P field at MShift/MWidth (+1) and then by Rate;
                      // 0 Hz while the PLL is disabled (Gate = enable bit)
} SUNXI_CLK_TYPE;

typedef struct {
  UINT32            Id;
  SUNXI_CLK_TYPE    Type;
  UINT32            Reg;
  UINT32            Gate;          // gate bit(s); 0 for none
  UINT32            Key;           // ORed into every write of Reg (key-protected gates)
  UINT64            Rate;          // SunxiClkFixed
  UINT32            Parent;        // SunxiClkGate
  UINT8             MShift;        // SunxiClkMod: divider M = field + 1 (MWidth 0: none)
  UINT8             MWidth;
  UINT8             NShift;        // divider N = field + 1 (NWidth 0: none)
  UINT8             NWidth;
  UINT8             MuxShift;
  UINT8             MuxWidth;
  CONST UINT32      *Parents;      // by mux value
  UINT8             ParentCount;
  UINT32            KeyReg;        // != 0: write Key into bits 15:0 of KeyReg before Reg
  UINT32            Flags;         // SUNXI_CLK_F_*
} SUNXI_CLK;

#define SUNXI_CLK_F_GATE_INVERTED  BIT0   // gate bit set = clock off

typedef struct {
  UINT32    Id;
  UINT32    Reg;
  UINT32    Mask;                  // set = de-asserted
} SUNXI_RESET;

typedef struct {
  CONST CHAR8          *Compatible;
  CONST SUNXI_CLK      *Clocks;
  UINTN                ClockCount;
  CONST SUNXI_RESET    *Resets;
  UINTN                ResetCount;
} SUNXI_CCU_DESC;

#define SUNXI_FIXED(Id, Rate) \
  { (Id), SunxiClkFixed, 0, 0, 0, (Rate), SUNXI_CLK_NONE, 0, 0, 0, 0, 0, 0, NULL, 0 }
#define SUNXI_GATE(Id, Reg, Gate, Parent) \
  { (Id), SunxiClkGate, (Reg), (Gate), 0, 0, (Parent), 0, 0, 0, 0, 0, 0, NULL, 0 }
#define SUNXI_GATE_KEY(Id, Reg, Gate, Key, Parent) \
  { (Id), SunxiClkGate, (Reg), (Gate), (Key), 0, (Parent), 0, 0, 0, 0, 0, 0, NULL, 0 }
//
// Gate whose write-protect key lives in a separate register (RTC block),
// optionally inverted.
//
#define SUNXI_GATE_KEYREG(Id, Reg, Gate, KeyReg, Key, Flags, Parent) \
  { (Id), SunxiClkGate, (Reg), (Gate), (Key), 0, (Parent), 0, 0, 0, 0, 0, 0, NULL, 0, (KeyReg), (Flags) }

//
// PLL with N at bits 15:8 and input divider M1 at bit 1 (sun55i/sun60i
// PLL_PERIx). PS/PW: post divider field (0 width: none); Div: fixed divider.
//
#define SUNXI_PLL_OUT(Id, Reg, Enable, PS, PW, Div) \
  { (Id), SunxiClkPllOut, (Reg), (Enable), 0, (Div), SUNXI_CLK_NONE, (PS), (PW), 8, 8, 1, 1, NULL, 0 }
//
// Mod clock whose register needs Key ORed into every write (update bit).
//
#define SUNXI_MOD_KEY(Id, Reg, Gate, MS, MW, NS, NW, XS, XW, Key, Parents) \
  { (Id), SunxiClkMod, (Reg), (Gate), (Key), 0, SUNXI_CLK_NONE, (MS), (MW), (NS), (NW), (XS), (XW), \
    (Parents), (UINT8)ARRAY_SIZE (Parents) }
#define SUNXI_MOD(Id, Reg, Gate, MS, MW, NS, NW, XS, XW, Parents) \
  { (Id), SunxiClkMod, (Reg), (Gate), 0, 0, SUNXI_CLK_NONE, (MS), (MW), (NS), (NW), (XS), (XW), \
    (Parents), (UINT8)ARRAY_SIZE (Parents) }

/**
  @param[out] Count  Number of descriptors.
  @return The SoC's CCU descriptors (one per CCU node compatible).
**/
CONST SUNXI_CCU_DESC *
EFIAPI
SunxiCcuGetDescriptors (
  OUT UINTN  *Count
  );

#endif // SUNXI_CCU_DATA_LIB_H_
