/** @file
  A733 HDMI audio for sunxi_audio: the I2S CPU DAI (\_SB.I2Sn, RADXA700)
  and the HDMI codec (\_SB.HDA0, RADXA710).

  An I2S node is published only when an allwinner,sunxi-snd-mach links it
  to the HDMI codec in the one format sunxi_audio implements (CPU master,
  I2S, 2 x 32-bit). Firmware releases the I2S reset, opens its gate and
  clocks it at 24.576 MHz from PLL_AUDIO1 DIV5. Both devices are added
  after the tree walk because the codec node comes first.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/IoLib.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>
#include "Sunxi.h"
#include "AmlCode.h"

#define I2S_HID              "RADXA700"
#define I2S_MAX              5
#define I2S_REG_SIZE         0xA0
#define I2S_TARGET_HZ        48000
#define I2S_SLOTS            2
#define I2S_SLOT_WIDTH       32
#define I2S_MODULE_HZ        24576000

#define HDMI_AUDIO_HID       "RADXA710"
#define HDMI_AUDIO_NAME      "HDA0"
#define HDMI_AUDIO_PATH      "\\_SB.HDA0"
#define DISPLAY_COMPATIBLE   "allwinner,display-engine-v352"

#define MACH_COMPATIBLE      "allwinner,sunxi-snd-mach"
#define HDMI_CODEC_COMPATIBLE  "allwinner,sunxi-snd-codec-hdmi"

#define CCU_PLL_AUDIO1       0x0280
#define   PLL_EN               BIT31
#define   PLL_LDO_EN           BIT30
#define   PLL_LOCK_EN          BIT29
#define   PLL_LOCK             BIT28
#define   PLL_OUTPUT_GATE      BIT27
#define   PLL_AUDIO1_P0(r)     ((((r) >> 20) & 0x7) + 1)
#define   PLL_AUDIO1_P1(r)     ((((r) >> 16) & 0x7) + 1)
#define   PLL_AUDIO1_N(r)      ((((r) >> 8) & 0xFF) + 1)
#define   PLL_AUDIO1_M1(r)     ((((r) >> 1) & 0x1) + 1)
#define   PLL_AUDIO1_DEFAULT   0x40147F00       // LDO on, P0 2, P1 5, N 128, M1 1 (reset value)
#define   PLL_AUDIO1_FACTORS   0x0077FF02       // P0, P1, N, M1 fields
#define PLL_REF_HZ           24000000ULL
#define PLL_LOCK_TIMEOUT_US  2000

#define CCU_I2S_CLK(n)       (0x1200 + (n) * 0x10)
#define CCU_I2S_BGR(n)       (0x120C + (n) * 0x10)
#define   I2S_CLK_GATE         BIT31
#define   I2S_CLK_SRC_DIV5     (2U << 24)

#define FIXED_DMA_WIDTH_32   2

typedef struct {
  INT32     Node;
  INT32     Codec;        // the HDMI codec node the machine links it to
  UINT32    Number;       // n of I2Sn
  UINT32    Slots;
  UINT32    SlotWidth;
  UINT32    MclkHz;
  UINT32    TxDrq;        // MAX_UINT32: none
  BOOLEAN   HdmiHub;
} I2S_LINK;

STATIC INT32    mI2sNodes[I2S_MAX];
STATIC UINTN    mI2sCount;
STATIC INT32    mHdmiCodecNode = -1;
STATIC INT32    mHdmiI2sNode   = -1;     // the I2S node published for the codec

STATIC
EFI_STATUS
FindBase (
  IN  CONST VOID   *Fdt,
  IN  CONST CHAR8  *Compatible,
  IN  UINT64       MinSize,
  OUT UINTN        *Base
  )
{
  INT32   Node;
  UINT64  Reg, Size;

  Node = FdtNodeOffsetByCompatible (Fdt, -1, Compatible);
  if ((Node < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Reg, &Size)) || (Size < MinSize)) {
    return EFI_NOT_FOUND;
  }

  *Base = (UINTN)Reg;
  return EFI_SUCCESS;
}

STATIC
BOOLEAN
GetU32 (
  IN  CONST VOID   *Fdt,
  IN  INT32        Node,
  IN  CONST CHAR8  *Name,
  OUT UINT32       *Value
  )
{
  CONST UINT32  *Cell;
  INT32         Length;

  Cell = fdt_getprop (Fdt, Node, Name, &Length);
  if ((Cell == NULL) || (Length != 4)) {
    return FALSE;
  }

  *Value = fdt32_to_cpu (*Cell);
  return TRUE;
}

/**
  The node a "sound-dai" property of Node points at, or -1.
**/
STATIC
INT32
SoundDai (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  UINT32  Phandle;

  if ((Node < 0) || !GetU32 (Fdt, Node, "sound-dai", &Phandle) || (Phandle == 0)) {
    return -1;
  }

  return fdt_node_offset_by_phandle (Fdt, Phandle);
}

/**
  n of an "i2sN..." node name.
**/
STATIC
BOOLEAN
I2sNumber (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  OUT UINT32      *Number
  )
{
  CONST CHAR8  *Name = fdt_get_name (Fdt, Node, NULL);

  if ((Name == NULL) || (AsciiStrnCmp (Name, "i2s", 3) != 0) || (Name[3] < '0') || (Name[3] >= '0' + I2S_MAX)) {
    return FALSE;
  }

  *Number = (UINT32)(Name[3] - '0');
  return TRUE;
}

/**
  The link of I2S node Node, from the enabled machine that names it as its
  CPU DAI; FALSE unless it is one sunxi_audio implements.
**/
STATIC
BOOLEAN
I2sReadLink (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  OUT I2S_LINK    *Link
  )
{
  INT32         Mach, Cpu, CodecChild, Length;
  UINT32        Phandle, Master, MclkFs = 0;
  CONST CHAR8   *Format;
  CONST UINT32  *Dmas;

  ZeroMem (Link, sizeof (*Link));
  Link->Node  = Node;
  Link->TxDrq = MAX_UINT32;
  Phandle     = fdt_get_phandle (Fdt, Node);
  if ((Phandle == 0) || !I2sNumber (Fdt, Node, &Link->Number)) {
    return FALSE;
  }

  for (Mach = FdtNodeOffsetByCompatible (Fdt, -1, MACH_COMPATIBLE); Mach >= 0;
       Mach = FdtNodeOffsetByCompatible (Fdt, Mach, MACH_COMPATIBLE))
  {
    if (!AcpiDtIsEnabled (Fdt, Mach)) {
      continue;
    }

    Cpu = FdtSubnodeOffset (Fdt, Mach, "soundcard-mach,cpu");
    if ((Cpu >= 0) && (SoundDai (Fdt, Cpu) == Node)) {
      break;
    }
  }

  if (Mach < 0) {
    DEBUG ((DEBUG_INFO, "%a: no enabled machine links %a\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return FALSE;
  }

  Format     = fdt_getprop (Fdt, Mach, "soundcard-mach,format", &Length);
  CodecChild = FdtSubnodeOffset (Fdt, Mach, "soundcard-mach,codec");
  Link->Codec = SoundDai (Fdt, CodecChild);
  if ((Format == NULL) || (AsciiStrCmp (Format, "i2s") != 0) ||
      !GetU32 (Fdt, Mach, "soundcard-mach,slot-num", &Link->Slots) ||
      !GetU32 (Fdt, Mach, "soundcard-mach,slot-width", &Link->SlotWidth) ||
      (Link->Slots != I2S_SLOTS) || (Link->SlotWidth != I2S_SLOT_WIDTH))
  {
    DEBUG ((DEBUG_WARN, "%a: %a: link format / slots not the I2S 2 x 32 sunxi_audio implements\n", __func__,
      fdt_get_name (Fdt, Node, NULL)));
    return FALSE;
  }

  //
  // The CPU DAI masters both clocks when frame-master and bitclock-master
  // point at the machine's cpu child.
  //
  Phandle = fdt_get_phandle (Fdt, Cpu);
  if ((Phandle == 0) ||
      !GetU32 (Fdt, Mach, "soundcard-mach,frame-master", &Master) || (Master != Phandle) ||
      !GetU32 (Fdt, Mach, "soundcard-mach,bitclock-master", &Master) || (Master != Phandle))
  {
    DEBUG ((DEBUG_WARN, "%a: %a: the CPU DAI is not the clock master\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return FALSE;
  }

  if ((Link->Codec < 0) || !AcpiDtIsEnabled (Fdt, Link->Codec) ||
      !AcpiDtIsCompatible (Fdt, Link->Codec, HDMI_CODEC_COMPATIBLE))
  {
    DEBUG ((DEBUG_INFO, "%a: %a: its codec is not the HDMI codec; not described\n", __func__,
      fdt_get_name (Fdt, Node, NULL)));
    return FALSE;
  }

  GetU32 (Fdt, Cpu, "soundcard-mach,mclk-fs", &MclkFs);
  Link->MclkHz  = MclkFs * I2S_TARGET_HZ;
  Link->HdmiHub = fdt_getprop (Fdt, Node, "tx-hub-en", NULL) != NULL;

  // dmas = <&dma tx-drq &dma rx-drq>, dma-names = "tx", "rx"
  Dmas = fdt_getprop (Fdt, Node, "dmas", &Length);
  if ((Dmas != NULL) && (Length >= 8)) {
    Link->TxDrq = fdt32_to_cpu (Dmas[1]);
  }

  return TRUE;
}

/**
  PLL_AUDIO1 DIV5, enabling the PLL with its default factors if it is off.
**/
STATIC
EFI_STATUS
AudioPllDiv5 (
  IN  UINTN   Ccu,
  OUT UINT64  *Rate
  )
{
  UINT32  Pll;
  UINTN   Waited;

  Pll = MmioRead32 (Ccu + CCU_PLL_AUDIO1);
  if ((Pll & PLL_EN) == 0) {
    MmioWrite32 (Ccu + CCU_PLL_AUDIO1, (Pll & ~PLL_AUDIO1_FACTORS) | (PLL_AUDIO1_DEFAULT & PLL_AUDIO1_FACTORS) | PLL_LDO_EN);
    MmioOr32 (Ccu + CCU_PLL_AUDIO1, PLL_EN | PLL_LOCK_EN);
    for (Waited = 0; (MmioRead32 (Ccu + CCU_PLL_AUDIO1) & PLL_LOCK) == 0; Waited += 10) {
      if (Waited >= PLL_LOCK_TIMEOUT_US) {
        DEBUG ((DEBUG_ERROR, "%a: PLL_AUDIO1 does not lock (%08x); switched off again\n", __func__,
          MmioRead32 (Ccu + CCU_PLL_AUDIO1)));
        MmioAnd32 (Ccu + CCU_PLL_AUDIO1, ~(UINT32)(PLL_EN | PLL_LOCK_EN));
        return EFI_TIMEOUT;
      }

      MicroSecondDelay (10);
    }

    MmioOr32 (Ccu + CCU_PLL_AUDIO1, PLL_OUTPUT_GATE);
    Pll = MmioRead32 (Ccu + CCU_PLL_AUDIO1);
    DEBUG ((DEBUG_INFO, "%a: PLL_AUDIO1 enabled: %08x\n", __func__, Pll));
  } else if ((Pll & PLL_OUTPUT_GATE) == 0) {
    DEBUG ((DEBUG_WARN, "%a: PLL_AUDIO1 runs with its output gated (%08x); left alone\n", __func__, Pll));
    return EFI_NOT_READY;
  }

  *Rate = PLL_REF_HZ * PLL_AUDIO1_N (Pll) / PLL_AUDIO1_M1 (Pll) / PLL_AUDIO1_P1 (Pll);
  return EFI_SUCCESS;
}

/**
  Release the I2S reset, open its bus gate and, when PLL_AUDIO1 can give
  it, run the module clock at 24.576 MHz. *ModuleHz is 0 if it does not.
**/
STATIC
EFI_STATUS
I2sEnable (
  IN  CONST VOID  *Fdt,
  IN  UINT32      Number,
  OUT UINT32      *ModuleHz
  )
{
  UINTN   Ccu;
  UINT64  Div5;
  UINT32  M;

  *ModuleHz = 0;
  if (EFI_ERROR (FindBase (Fdt, "allwinner,sun60iw2-ccu", CCU_I2S_BGR (I2S_MAX - 1) + 4, &Ccu))) {
    DEBUG ((DEBUG_ERROR, "%a: CCU registers not found\n", __func__));
    return EFI_NOT_FOUND;
  }

  MmioOr32 (Ccu + CCU_I2S_BGR (Number), BIT16);
  MmioOr32 (Ccu + CCU_I2S_BGR (Number), BIT0);

  if (!EFI_ERROR (AudioPllDiv5 (Ccu, &Div5)) && (Div5 % I2S_MODULE_HZ == 0) &&
      (Div5 / I2S_MODULE_HZ >= 1) && (Div5 / I2S_MODULE_HZ <= 32))
  {
    M = (UINT32)(Div5 / I2S_MODULE_HZ);
    MmioWrite32 (Ccu + CCU_I2S_CLK (Number), I2S_CLK_SRC_DIV5 | (M - 1));
    MmioWrite32 (Ccu + CCU_I2S_CLK (Number), I2S_CLK_GATE | I2S_CLK_SRC_DIV5 | (M - 1));
    *ModuleHz = I2S_MODULE_HZ;
  } else {
    DEBUG ((DEBUG_WARN, "%a: I2S%u module clock not set (no 24.576 MHz from PLL_AUDIO1)\n", __func__, Number));
  }

  DEBUG ((DEBUG_INFO, "%a: I2S%u CLK %08x BGR %08x PLL_AUDIO1 %08x\n", __func__, Number,
    MmioRead32 (Ccu + CCU_I2S_CLK (Number)), MmioRead32 (Ccu + CCU_I2S_BGR (Number)),
    MmioRead32 (Ccu + CCU_PLL_AUDIO1)));
  return EFI_SUCCESS;
}

STATIC
VOID
I2sPublish (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node
  )
{
  AML_BUFFER  Device, Resources, Extra;
  CONST VOID  *Fdt = Context->Fdt;
  I2S_LINK    Link;
  UINT64      Base, Size;
  UINT32      ModuleHz;
  UINT16      Channel;
  UINTN       Count = 0;
  CHAR8       Name[5];
  UINT8       FixedDma[6];
  BOOLEAN     Dma = FALSE;

  if (!I2sReadLink (Fdt, Node, &Link)) {
    return;
  }

  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) || (Size < I2S_REG_SIZE) || ((Base + Size) > MAX_UINT32)) {
    DEBUG ((DEBUG_ERROR, "%a: I2S%u reg unusable; not published\n", __func__, Link.Number));
    return;
  }

  if (EFI_ERROR (I2sEnable (Fdt, Link.Number, &ModuleHz))) {
    DEBUG ((DEBUG_ERROR, "%a: I2S%u not published\n", __func__, Link.Number));
    return;
  }

  AmlBufferInit (&Resources);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)Base, (UINT32)Size);
  if ((Link.TxDrq != MAX_UINT32) && SunxiDmaChannelFor (Link.TxDrq, &Channel)) {
    // FixedDMA (ACPI 6.5 6.4.2.10): tag 0x55, request line, channel, width
    FixedDma[0] = 0x55;
    FixedDma[1] = (UINT8)Link.TxDrq;
    FixedDma[2] = (UINT8)(Link.TxDrq >> 8);
    FixedDma[3] = (UINT8)Channel;
    FixedDma[4] = (UINT8)(Channel >> 8);
    FixedDma[5] = FIXED_DMA_WIDTH_32;
    AmlBufferAppend (&Resources, FixedDma, sizeof (FixedDma));
    Dma = TRUE;
  }

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  SunxiDsdAddString (&Extra, &Count, "sunxi,i2s-link-format", "i2s");
  SunxiDsdAddString (&Extra, &Count, "sunxi,i2s-direction", "render");
  SunxiDsdAddString (&Extra, &Count, "sunxi,i2s-clock-master", "cpu");
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,i2s-slots", Link.Slots);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,i2s-slot-width", Link.SlotWidth);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,i2s-mclk-hz", Link.MclkHz);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,i2s-hdmi-hub", Link.HdmiHub ? 1 : 0);
  if (ModuleHz != 0) {
    SunxiDsdAddInteger (&Extra, &Count, "sunxi,input-clock-hz", ModuleHz);
  }

  if ((Link.Codec == mHdmiCodecNode) && (mHdmiI2sNode < 0)) {
    SunxiDsdAddString (&Extra, &Count, "sunxi,i2s-codec", HDMI_AUDIO_PATH);
    mHdmiI2sNode   = Node;
  }

  AsciiSPrint (Name, sizeof (Name), "I2S%u", Link.Number);
  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", I2S_HID);
  AmlGenNameInteger (&Device, "_UID", Link.Number);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, Name, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, Name);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a) at 0x%lx/0x%lx, module %u Hz, FixedDMA %a (DRQ %u)\n", __func__, Name,
    I2S_HID, fdt_get_name (Fdt, Node, NULL), Base, Size, ModuleHz, Dma ? "yes" : "no", Link.TxDrq));

  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC
VOID
I2sAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  if (mI2sCount >= I2S_MAX) {
    DEBUG ((DEBUG_WARN, "%a: %a skipped: more than %u I2S nodes\n", __func__, fdt_get_name (Context->Fdt, Node, NULL), I2S_MAX));
    return;
  }

  mI2sNodes[mI2sCount++] = Node;
}

STATIC
VOID
I2sEnd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     UINTN               Count
  )
{
  UINTN  Index;

  for (Index = 0; Index < mI2sCount; Index++) {
    I2sPublish (Scope, Context, mI2sNodes[Index]);
  }
}

STATIC
VOID
HdmiAudioAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  if (Index != 0) {
    DEBUG ((DEBUG_WARN, "%a: only one HDMI audio codec is described; %a skipped\n", __func__, fdt_get_name (Context->Fdt, Node, NULL)));
    return;
  }

  mHdmiCodecNode = Node;
}

STATIC
VOID
HdmiAudioEnd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     UINTN               Count
  )
{
  AML_BUFFER   Device, Resources, Extra;
  CONST VOID   *Fdt = Context->Fdt;
  CONST CHAR8  *I2sPath, *DisplayPath = NULL;
  INT32        Display;
  UINTN        Properties = 0;

  if (mHdmiCodecNode < 0) {
    return;
  }

  I2sPath = (mHdmiI2sNode >= 0) ? AcpiNamespaceLookup (Context->Namespace, mHdmiI2sNode) : NULL;
  if (I2sPath == NULL) {
    DEBUG ((DEBUG_ERROR, "%a: no I2S provider was published for the HDMI codec; HDA0 not published\n", __func__));
    return;
  }

  Display = AcpiDtFindCompatible (Fdt, DISPLAY_COMPATIBLE);
  if (Display >= 0) {
    DisplayPath = AcpiNamespaceLookup (Context->Namespace, Display);
  }

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Properties, Fdt);
  SunxiDsdAddString (&Extra, &Properties, "sunxi,i2s-controller", I2sPath);
  if (DisplayPath != NULL) {
    SunxiDsdAddString (&Extra, &Properties, "sunxi,hdmi-controller", DisplayPath);
  }

  AmlBufferInit (&Resources);
  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", HDMI_AUDIO_HID);
  AmlGenNameInteger (&Device, "_UID", 0);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDependency (&Device, I2sPath);
  DsdtAddDevicePropertiesEx (&Device, Fdt, mHdmiCodecNode, &Extra, Properties);
  AmlGenDevice (Scope, HDMI_AUDIO_NAME, &Device);
  AcpiNamespaceRecord (Context->Namespace, mHdmiCodecNode, DSDT_SYSTEM_BUS, HDMI_AUDIO_NAME);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a): I2S %a, HDMI %a\n", __func__, HDMI_AUDIO_NAME, HDMI_AUDIO_HID,
    fdt_get_name (Fdt, mHdmiCodecNode, NULL), I2sPath, (DisplayPath != NULL) ? DisplayPath : "(none)"));

  AmlBufferFree (&Device);
  AmlBufferFree (&Resources);
  AmlBufferFree (&Extra);
}

STATIC CONST CHAR8 *CONST  mI2sCompatible[] = {
  "allwinner,sunxi-snd-plat-i2s",
  NULL
};

STATIC CONST CHAR8 *CONST  mHdmiAudioCompatible[] = {
  HDMI_CODEC_COMPATIBLE,
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiI2s = {
  .Name       = "sunxi I2S",
  .Compatible = mI2sCompatible,
  .Add        = I2sAdd,
  .End        = I2sEnd
};

CONST ACPI_DRIVER  gAcpiDriverSunxiHdmiAudio = {
  .Name       = "sunxi HDMI audio",
  .Compatible = mHdmiAudioCompatible,
  .Add        = HdmiAudioAdd,
  .End        = HdmiAudioEnd
};
