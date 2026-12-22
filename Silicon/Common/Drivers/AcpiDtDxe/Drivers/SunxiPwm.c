/** @file
  Allwinner PWM controllers (\_SB.PWMn, RADXA130) for sunxi_pwm. Channels
  already running (the fan) are flagged for retention; firmware routes the
  pins.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/FdtDeviceLib.h>
#include <Library/IoLib.h>
#include <Library/PrintLib.h>
#include "Sunxi.h"

#define PWM_HID        "RADXA130"
#define PWM_FAN_HID    "RADXA511"
#define PWM_SOURCE_HZ  24000000
#define PWM_CHANNELS   10
#define PWM_PER        0x80

//
// The controller's "pwmN" alias number (the namespace and _UID follow it),
// or -1 when it has none.
//
STATIC
INT32
PwmAliasIndex (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  CHAR8 Alias[8];
  CONST CHAR8 *Path;
  INT32 Number;

  for (Number = 0; Number < 10; Number++) {
    AsciiSPrint (Alias, sizeof (Alias), "pwm%d", Number);
    Path = fdt_get_alias (Fdt, Alias);
    if ((Path != NULL) && (fdt_path_offset (Fdt, Path) == Node)) return Number;
  }
  return -1;
}

//
// sunxi_pep DEV2 profile: component 0 of \_SB.PWMn is bit 0 of its BGR
// word (R_PWM: R_CCU +0x13C, PWM0: CCU +0x784), claimed by PEP0; sunxi_pep
// allowlists the same addresses.
//
#define PWM_BUS_GATE  BIT0
#define PWM_RESET     BIT16

typedef struct {
  INT32          Alias;
  CONST CHAR8    *Compatible;
  UINT32         Bgr;
  INT32          Node;              // -2: not decided yet, -1: not managed
  UINT32         Gate;
} PWM_PEP_PROFILE;

STATIC PWM_PEP_PROFILE  mPwmPep[] = {
  { 2, "allwinner,sunxi-pwm-v204", 0x13C, -2, 0 },
  { 0, "allwinner,sunxi-pwm-v203", 0x784, -2, 0 },
};

//
// Decide once whether a controller can be handed to the PEP; both PEP0 and
// PWMn ask, in either order, and must agree. Every condition the firmware
// can see is checked here; what it cannot see (other writers of the BGR
// word, other users of the authorized pins) is asserted for every board
// this firmware is built for.
//
STATIC
INT32
PwmPepDecide (
  IN     CONST VOID       *Fdt,
  IN OUT PWM_PEP_PROFILE  *Profile
  )
{
  CONST UINT32 *Clocks;
  UINT64 Base, Size, CcuBase, CcuSize;
  UINT32 Enabled, Gate;
  INT32 Node, Ccu, Length;

  for (Node = FdtNodeOffsetByCompatible (Fdt, -1, Profile->Compatible); Node >= 0;
       Node = FdtNodeOffsetByCompatible (Fdt, Node, Profile->Compatible)) {
    if (AcpiDtIsEnabled (Fdt, Node) && (PwmAliasIndex (Fdt, Node) == Profile->Alias)) break;
  }
  if (Node < 0) {
    DEBUG ((DEBUG_WARN, "%a: no enabled pwm%d (%a); not in DEV2\n", __func__, Profile->Alias, Profile->Compatible));
    return -1;
  }
  Clocks = fdt_getprop (Fdt, Node, "clocks", &Length);
  Ccu = (Clocks != NULL) && (Length >= (INT32)sizeof (UINT32)) ? AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (Clocks[0])) : -1;
  if ((Ccu < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, Ccu, 0, &CcuBase, &CcuSize)) || (CcuSize < Profile->Bgr + 4) ||
      (CcuBase + Profile->Bgr > MAX_UINT32) || EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size))) {
    DEBUG ((DEBUG_WARN, "%a: pwm%d clock controller or registers unknown; not in DEV2\n", __func__, Profile->Alias));
    return -1;
  }

  //
  // The same clock / reset hand-off PwmAdd does (idempotent): the gate
  // must be on and the reset released before the controller is read.
  //
  FdtDeviceSetClockRate (Fdt, Node, "clk_pwm", PWM_SOURCE_HZ);
  if (EFI_ERROR (FdtDeviceEnableClocks (Fdt, Node, TRUE)) || EFI_ERROR (FdtDeviceSetResets (Fdt, Node, FALSE))) {
    DEBUG ((DEBUG_WARN, "%a: pwm%d clocks / reset unavailable; not in DEV2\n", __func__, Profile->Alias));
    return -1;
  }
  Profile->Gate = (UINT32)CcuBase + Profile->Bgr;
  Gate          = MmioRead32 (Profile->Gate);
  if ((Gate & (PWM_BUS_GATE | PWM_RESET)) != (PWM_BUS_GATE | PWM_RESET)) {
    DEBUG ((DEBUG_WARN, "%a: CCU 0x%08x = 0x%08x: pwm%d bus gate off or in reset; not in DEV2\n", __func__, Profile->Gate, Gate, Profile->Alias));
    return -1;
  }
  Enabled = MmioRead32 ((UINTN)Base + PWM_PER);
  if (Enabled != 0) {
    DEBUG ((DEBUG_WARN, "%a: pwm%d channels 0x%03x running; not in DEV2\n", __func__, Profile->Alias, Enabled));
    return -1;
  }
  DEBUG ((DEBUG_INFO, "%a: pwm%d (%a) managed by PEP0: CCU 0x%08x = 0x%08x, channels off\n", __func__, Profile->Alias,
    fdt_get_name (Fdt, Node, NULL), Profile->Gate, Gate));
  return Node;
}

STATIC
PWM_PEP_PROFILE *
PwmPepProfile (
  IN CONST VOID  *Fdt,
  IN UINTN       Index
  )
{
  if (Index >= ARRAY_SIZE (mPwmPep)) return NULL;
  if (mPwmPep[Index].Node == -2) mPwmPep[Index].Node = PwmPepDecide (Fdt, &mPwmPep[Index]);
  return &mPwmPep[Index];
}

BOOLEAN
SunxiPwmPepManaged (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  OUT UINT32      *GateAddress OPTIONAL
  )
{
  PWM_PEP_PROFILE *Profile;
  UINTN Index;

  for (Index = 0; (Profile = PwmPepProfile (Fdt, Index)) != NULL; Index++) {
    if ((Profile->Node >= 0) && ((Node < 0) || (Node == Profile->Node))) {
      if (GateAddress != NULL) *GateAddress = Profile->Gate;
      return TRUE;
    }
  }
  return FALSE;
}

BOOLEAN
SunxiPwmPepProfile (
  IN  CONST VOID  *Fdt,
  IN  UINTN       Index,
  OUT UINT32      *Alias,
  OUT UINT32      *GateAddress
  )
{
  PWM_PEP_PROFILE *Profile = PwmPepProfile (Fdt, Index);

  if (Profile == NULL) return FALSE;      // past the end of the list
  *Alias       = (UINT32)Profile->Alias;
  *GateAddress = (Profile->Node >= 0) ? Profile->Gate : 0;   // 0: not handed over
  return TRUE;
}

STATIC
VOID
PwmAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER Device, Resources, Extra;
  CONST VOID *Fdt = Context->Fdt;
  CONST UINT32 *Children;
  CHAR8 Name[5];
  UINT64 Base, Size, Count64, SourceHz;
  UINT32 ChannelMask = 0, Retain, Channels = PWM_CHANNELS, Channel;
  INT32 Length, Child, Alias;
  UINTN Count = 0;

  Alias = PwmAliasIndex (Fdt, Node);
  if (Alias < 0) {
    DEBUG ((DEBUG_WARN, "%a: %a has no pwmN alias; not published\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return;
  }
  Index = (UINTN)Alias;
  if (!DsdtDeviceName (Name, "PWM", "PW", Index)) return;
  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size))) return;
  if (!EFI_ERROR (AcpiDtGetInteger (Fdt, Node, "pwm-number", &Count64)) && (Count64 != 0) && (Count64 <= 32)) {
    Channels = (UINT32)Count64;
  }

  //
  // R_PWM (v204) has a module clock whose mux resets to the DCXO: select
  // SYS_CLK24M. PWM0/1 run straight from SYS_CLK24M behind their bus gate.
  // Either way the first clock's rate is the waveform source.
  //
  // (PWM0/1 have no "clk_pwm": the call is a harmless not-found there.)
  FdtDeviceSetClockRate (Fdt, Node, "clk_pwm", PWM_SOURCE_HZ);
  if (EFI_ERROR (FdtDeviceEnableClocks (Fdt, Node, TRUE)) || EFI_ERROR (FdtDeviceSetResets (Fdt, Node, FALSE))) {
    DEBUG ((DEBUG_ERROR, "%a: %a clocks / reset unavailable; not published\n", __func__, Name));
    return;
  }
  if (EFI_ERROR (FdtDeviceGetClockRate (Fdt, Node, NULL, &SourceHz)) || (SourceHz == 0)) {
    DEBUG ((DEBUG_ERROR, "%a: %a source clock rate unknown; not published\n", __func__, Name));
    return;
  }

  Children = fdt_getprop (Fdt, Node, "sunxi-pwms", &Length);
  for (Channel = 0; (Children != NULL) && (Channel < Channels) && ((Channel + 1) * sizeof (UINT32) <= (UINT32)Length); Channel++) {
    Child = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (Children[Channel]));
    if ((Child < 0) || !AcpiDtIsEnabled (Fdt, Child)) continue;
    if (EFI_ERROR (FdtDeviceSetPinctrlState (Fdt, Child, "active"))) {
      DEBUG ((DEBUG_WARN, "%a: %a channel %u: no active pinmux; not authorized\n", __func__, Name, Channel));
      continue;
    }
    ChannelMask |= 1U << Channel;
  }
  Retain = MmioRead32 ((UINTN)Base + PWM_PER) & ChannelMask;

  AmlBufferInit (&Resources);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)Base, (UINT32)Size);

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,pwm-channel-count", Channels);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,pwm-channel-mask", ChannelMask);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,pwm-retain-mask", Retain);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,pwm-pinmux-mask", 0);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,pwm-clock0-hz", SourceHz);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", PWM_HID);
  AmlGenNameInteger (&Device, "_UID", Index);
  AmlGenCurrentResources (&Device, &Resources);
  if (SunxiPwmPepManaged (Fdt, Node, NULL)) DsdtAddDependency (&Device, "\\_SB.PEP0");
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, Name, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, Name);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a), channels 0x%03x, retained 0x%03x, source %lu Hz\n", __func__, Name, PWM_HID,
    fdt_get_name (Fdt, Node, NULL), ChannelMask, Retain, SourceHz));
  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

//
// \_SB.FANn (RADXA511) for sunxi_pwm_fan: empty _CRS, _DEP on the PWM
// controller, _DSD compatible "pwm-fan", common props, pwms = {provider
// path String, local channel, period ns, flags} and cooling-levels. The
// waveform itself was started by SunxiPwmDxe and is retained by PWMn.
//
STATIC
VOID
PwmFanAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER Device, Resources, Extra, Elements;
  CONST VOID *Fdt = Context->Fdt;
  CONST UINT32 *Pwms, *Levels;
  CONST CHAR8 *Provider;
  CHAR8 Name[5], Path[64];
  INT32 Length, LevelsLength, Controller;
  UINTN Count = 0, Level, In, Out, Pad;

  if (!DsdtDeviceName (Name, "FAN", "FA", Index)) return;
  Pwms = fdt_getprop (Fdt, Node, "pwms", &Length);
  Levels = fdt_getprop (Fdt, Node, "cooling-levels", &LevelsLength);
  if ((Pwms == NULL) || (Length != 4 * sizeof (UINT32)) || (Levels == NULL) || (LevelsLength < (INT32)sizeof (UINT32))) {
    DEBUG ((DEBUG_WARN, "%a: %a needs pwms <&pwm channel period flags> and cooling-levels; not published\n", __func__, Name));
    return;
  }
  Controller = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (Pwms[0]));
  Provider = (Controller >= 0) ? AcpiNamespaceLookup (Context->Namespace, Controller) : NULL;
  if (Provider == NULL) {
    DEBUG ((DEBUG_WARN, "%a: %a: PWM controller not in the namespace; not published\n", __func__, Name));
    return;
  }

  //
  // The contract spells the provider without NameSeg padding ("\_SB.PWM1",
  // not the namespace's "\_SB_.PWM1"): drop each segment's trailing '_'.
  //
  for (Out = 0, In = 0; (Provider[In] != '\0') && (Out + 1 < sizeof (Path)); In++) {
    if ((Provider[In] == '_') && ((Provider[In + 1] == '.') || (Provider[In + 1] == '_') || (Provider[In + 1] == '\0')) &&
        (Out > 0) && (Path[Out - 1] != '\\') && (Path[Out - 1] != '.')) {
      //
      // A trailing pad: only when every character up to the separator is '_'.
      //
      for (Pad = In; Provider[Pad] == '_'; Pad++) ;
      if ((Provider[Pad] == '.') || (Provider[Pad] == '\0')) { In = Pad - 1; continue; }
    }
    Path[Out++] = Provider[In];
  }
  Path[Out] = '\0';

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  AmlBufferInit (&Elements);
  AmlGenString (&Elements, Path);
  AmlGenInteger (&Elements, fdt32_to_cpu (Pwms[1]));
  AmlGenInteger (&Elements, fdt32_to_cpu (Pwms[2]));
  AmlGenInteger (&Elements, fdt32_to_cpu (Pwms[3]));
  SunxiDsdAddPackage (&Extra, &Count, "pwms", &Elements, 4);
  AmlBufferFree (&Elements);
  AmlBufferInit (&Elements);
  for (Level = 0; Level < (UINTN)LevelsLength / sizeof (UINT32); Level++) {
    AmlGenInteger (&Elements, fdt32_to_cpu (Levels[Level]));
  }
  SunxiDsdAddPackage (&Extra, &Count, "cooling-levels", &Elements, Level);
  AmlBufferFree (&Elements);

  AmlBufferInit (&Resources);
  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", PWM_FAN_HID);
  AmlGenNameInteger (&Device, "_UID", Index);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDependencies (&Device, &Provider, 1);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, Name, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, Name);
  DEBUG ((DEBUG_INFO, "%a: %a is %a on %a channel %u, %u ns, %u levels\n", __func__, Name, PWM_FAN_HID, Path,
    fdt32_to_cpu (Pwms[1]), fdt32_to_cpu (Pwms[2]), (UINT32)Level));
  AmlBufferFree (&Device);
  AmlBufferFree (&Resources);
  AmlBufferFree (&Extra);
}

STATIC CONST CHAR8 *CONST  mPwmFanCompatible[] = {
  "pwm-fan",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiPwmFan = {
  .Name       = "sunxi PWM fan",
  .Compatible = mPwmFanCompatible,
  .Add        = PwmFanAdd
};

STATIC CONST CHAR8 *CONST  mPwmCompatible[] = {
  "allwinner,sunxi-pwm-v203",
  "allwinner,sunxi-pwm-v204",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiPwm = {
  .Name       = "sunxi PWM",
  .Compatible = mPwmCompatible,
  .Add        = PwmAdd
};
