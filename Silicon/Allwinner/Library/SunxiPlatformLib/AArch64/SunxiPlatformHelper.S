//
//  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.
//
//  SPDX-License-Identifier: GPL-2.0-or-later
//

#include <AsmMacroLib.h>

//
// Called by PeilessSec before anything else, with the registers the vendor
// BL31 handed to BL33. Record x0-x3 for diagnostics; x6 must be preserved
// (PeilessSec keeps the transfer list pointer there).
//
ASM_FUNC(ArmPlatformPeiBootAction)
  adrp  x9, ASM_PFX(mSunxiEntryArgs)
  add   x9, x9, :lo12:ASM_PFX(mSunxiEntryArgs)
  stp   x0, x1, [x9]
  stp   x2, x3, [x9, #16]
  ret
