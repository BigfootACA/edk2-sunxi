## @file
#  FvMain modules of AllwinnerPkg. Included inside [FV.FvMain].
#
#  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
#  SPDX-License-Identifier: GPL-2.0-or-later
##

  INF Silicon/Allwinner/Drivers/SunxiFdtPlatformDxe/SunxiFdtPlatformDxe.inf
  INF Silicon/Allwinner/Drivers/SunxiWatchdogDxe/SunxiWatchdogDxe.inf
  INF Silicon/Allwinner/Drivers/SunxiPwmDxe/SunxiPwmDxe.inf
  INF Silicon/Allwinner/Drivers/SunxiScpDxe/SunxiScpDxe.inf
  INF Silicon/Allwinner/Drivers/SunxiDramParaDxe/SunxiDramParaDxe.inf
  INF Silicon/Allwinner/Drivers/SunxiCcuDxe/SunxiCcuDxe.inf
  INF Silicon/Allwinner/Drivers/SunxiPinctrlDxe/SunxiPinctrlDxe.inf
  INF Silicon/Allwinner/Drivers/SunxiTwiDxe/SunxiTwiDxe.inf
  INF Silicon/Allwinner/Drivers/SunxiSmhcDxe/SunxiSmhcDxe.inf
  INF Silicon/Allwinner/Drivers/SunxiCeRngDxe/SunxiCeRngDxe.inf
!ifdef SUNXI_FMP_GUID
  INF FILE_GUID = $(SUNXI_FMP_GUID) FmpDevicePkg/FmpDxe/FmpDxe.inf
!endif
