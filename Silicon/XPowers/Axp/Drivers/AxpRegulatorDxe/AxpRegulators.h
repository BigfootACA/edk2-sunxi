/** @file
  X-Powers PMIC regulator tables.

  AXP8191: register map and voltage ranges from the vendor BSP
  (radxa/allwinner-bsp drivers/power/regulator/axp2101-regulator.c,
  drivers/power/include/axp2101.h).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef AXP_REGULATORS_H_
#define AXP_REGULATORS_H_

typedef struct {
  UINT32    MinMicroVolts;
  UINT8     MinSel;
  UINT8     MaxSel;
  UINT32    StepMicroVolts;
} AXP_RANGE;

typedef struct {
  CONST CHAR8        *Name;         // DT node name under "regulators"
  UINT8              VoltageReg;    // 0: switch, no voltage control
  UINT8              VoltageMask;
  UINT8              EnableReg;
  UINT8              EnableMask;
  CONST AXP_RANGE    *Ranges;
  UINT8              RangeCount;
} AXP_REGULATOR;

typedef struct {
  CONST CHAR8            *Compatible;
  CONST AXP_REGULATOR    *Regulators;
  UINTN                  RegulatorCount;
} AXP_CHIP;

#define AXP_LINEAR(Name, VReg, VMask, EReg, EMask, Ranges) \
  { (Name), (VReg), (VMask), (EReg), (EMask), (Ranges), (UINT8)ARRAY_SIZE (Ranges) }
#define AXP_SWITCH(Name, EReg, EMask) \
  { (Name), 0, 0, (EReg), (EMask), NULL, 0 }

//
// AXP8191
//
#define AXP8191_DCDC_CTL1  0x10
#define AXP8191_DCDC_CTL2  0x11
#define AXP8191_LDO_CTL1   0x20
#define AXP8191_LDO_CTL2   0x21
#define AXP8191_LDO_CTL3   0x22
#define AXP8191_LDO_CTL4   0x23

STATIC CONST AXP_RANGE  mAxp8191Dcdc1[] = {
  { 1000000, 0x00, 0x1c, 100000 },
};
STATIC CONST AXP_RANGE  mAxp8191DcdcA[] = {     // dcdc2-5, dcdc7
  {  500000, 0x00, 0x46, 10000 },
  { 1220000, 0x47, 0x57, 20000 },
};
STATIC CONST AXP_RANGE  mAxp8191Dcdc6[] = {
  {  500000, 0x00, 0x46, 10000 },
  { 1220000, 0x47, 0x57, 20000 },
  { 1800000, 0x58, 0x67, 20000 },
  { 2440000, 0x68, 0x70, 40000 },
};
STATIC CONST AXP_RANGE  mAxp8191DcdcB[] = {     // dcdc8, dcdc9
  {  500000, 0x00, 0x46, 10000 },
  { 1220000, 0x47, 0x57, 20000 },
  { 1900000, 0x58, 0x67, 100000 },
};
STATIC CONST AXP_RANGE  mAxp8191Ldo[] = {       // aldo/bldo/cldo/dldo: 0.5-3.4 V
  { 500000, 0x00, 0x1d, 100000 },
};
STATIC CONST AXP_RANGE  mAxp8191Eldo[] = {      // 0.5-1.5 V
  { 500000, 0x00, 0x28, 25000 },
};

STATIC CONST AXP_REGULATOR  mAxp8191Regulators[] = {
  AXP_LINEAR ("dcdc1", 0x12, 0x1F, AXP8191_DCDC_CTL1, BIT0, mAxp8191Dcdc1),
  AXP_LINEAR ("dcdc2", 0x13, 0x7F, AXP8191_DCDC_CTL1, BIT1, mAxp8191DcdcA),
  AXP_LINEAR ("dcdc3", 0x14, 0x7F, AXP8191_DCDC_CTL1, BIT2, mAxp8191DcdcA),
  AXP_LINEAR ("dcdc4", 0x15, 0x7F, AXP8191_DCDC_CTL1, BIT3, mAxp8191DcdcA),
  AXP_LINEAR ("dcdc5", 0x16, 0x7F, AXP8191_DCDC_CTL1, BIT4, mAxp8191DcdcA),
  AXP_LINEAR ("dcdc6", 0x17, 0x7F, AXP8191_DCDC_CTL1, BIT5, mAxp8191Dcdc6),
  AXP_LINEAR ("dcdc7", 0x18, 0x7F, AXP8191_DCDC_CTL1, BIT6, mAxp8191DcdcA),
  AXP_LINEAR ("dcdc8", 0x19, 0x7F, AXP8191_DCDC_CTL1, BIT7, mAxp8191DcdcB),
  AXP_LINEAR ("dcdc9", 0x1A, 0x7F, AXP8191_DCDC_CTL2, BIT0, mAxp8191DcdcB),
  AXP_SWITCH ("dc1sw1", AXP8191_DCDC_CTL2, BIT3),
  AXP_SWITCH ("dc1sw2", AXP8191_DCDC_CTL2, BIT4),
  AXP_LINEAR ("aldo1", 0x24, 0x1F, AXP8191_LDO_CTL1, BIT0, mAxp8191Ldo),
  AXP_LINEAR ("aldo2", 0x25, 0x1F, AXP8191_LDO_CTL1, BIT1, mAxp8191Ldo),
  AXP_LINEAR ("aldo3", 0x26, 0x1F, AXP8191_LDO_CTL1, BIT2, mAxp8191Ldo),
  AXP_LINEAR ("aldo4", 0x27, 0x1F, AXP8191_LDO_CTL1, BIT3, mAxp8191Ldo),
  AXP_LINEAR ("aldo5", 0x28, 0x1F, AXP8191_LDO_CTL1, BIT4, mAxp8191Ldo),
  AXP_LINEAR ("aldo6", 0x29, 0x1F, AXP8191_LDO_CTL1, BIT5, mAxp8191Ldo),
  AXP_LINEAR ("bldo1", 0x2A, 0x1F, AXP8191_LDO_CTL1, BIT6, mAxp8191Ldo),
  AXP_LINEAR ("bldo2", 0x2B, 0x1F, AXP8191_LDO_CTL1, BIT7, mAxp8191Ldo),
  AXP_LINEAR ("bldo3", 0x2C, 0x1F, AXP8191_LDO_CTL2, BIT0, mAxp8191Ldo),
  AXP_LINEAR ("bldo4", 0x2D, 0x1F, AXP8191_LDO_CTL2, BIT1, mAxp8191Ldo),
  AXP_LINEAR ("bldo5", 0x2E, 0x1F, AXP8191_LDO_CTL2, BIT2, mAxp8191Ldo),
  AXP_LINEAR ("cldo1", 0x2F, 0x1F, AXP8191_LDO_CTL2, BIT3, mAxp8191Ldo),
  AXP_LINEAR ("cldo2", 0x30, 0x1F, AXP8191_LDO_CTL2, BIT4, mAxp8191Ldo),
  AXP_LINEAR ("cldo3", 0x31, 0x1F, AXP8191_LDO_CTL2, BIT5, mAxp8191Ldo),
  AXP_LINEAR ("cldo4", 0x32, 0x1F, AXP8191_LDO_CTL2, BIT6, mAxp8191Ldo),
  AXP_LINEAR ("cldo5", 0x33, 0x1F, AXP8191_LDO_CTL2, BIT7, mAxp8191Ldo),
  AXP_LINEAR ("dldo1", 0x34, 0x1F, AXP8191_LDO_CTL3, BIT0, mAxp8191Ldo),
  AXP_LINEAR ("dldo2", 0x35, 0x1F, AXP8191_LDO_CTL3, BIT1, mAxp8191Ldo),
  AXP_LINEAR ("dldo3", 0x36, 0x1F, AXP8191_LDO_CTL3, BIT2, mAxp8191Ldo),
  AXP_LINEAR ("dldo4", 0x37, 0x1F, AXP8191_LDO_CTL3, BIT3, mAxp8191Ldo),
  AXP_LINEAR ("dldo5", 0x38, 0x1F, AXP8191_LDO_CTL3, BIT4, mAxp8191Ldo),
  AXP_LINEAR ("dldo6", 0x39, 0x1F, AXP8191_LDO_CTL3, BIT5, mAxp8191Ldo),
  AXP_LINEAR ("eldo1", 0x3A, 0x3F, AXP8191_LDO_CTL3, BIT6, mAxp8191Eldo),
  AXP_LINEAR ("eldo2", 0x3B, 0x3F, AXP8191_LDO_CTL3, BIT7, mAxp8191Eldo),
  AXP_LINEAR ("eldo3", 0x3C, 0x3F, AXP8191_LDO_CTL4, BIT0, mAxp8191Eldo),
  AXP_LINEAR ("eldo4", 0x3D, 0x3F, AXP8191_LDO_CTL4, BIT1, mAxp8191Eldo),
  AXP_LINEAR ("eldo5", 0x3E, 0x3F, AXP8191_LDO_CTL4, BIT2, mAxp8191Eldo),
  AXP_LINEAR ("eldo6", 0x3F, 0x3F, AXP8191_LDO_CTL4, BIT3, mAxp8191Eldo),
};

STATIC CONST AXP_CHIP  mAxpChips[] = {
  { "x-powers,axp8191", mAxp8191Regulators, ARRAY_SIZE (mAxp8191Regulators) },
};

#endif // AXP_REGULATORS_H_
