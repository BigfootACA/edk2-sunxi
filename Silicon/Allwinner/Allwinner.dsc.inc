## @file
#  Allwinner (all sunxi SoCs): BOOT0/BL31 hand-off, DT-driven platform
#  libraries and the Allwinner variant of the 16550 UART.
#
#  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
#  SPDX-License-Identifier: GPL-2.0-or-later
##

!include Silicon/Common/Common.dsc.inc

[LibraryClasses.common]
  SunxiBootInfoLib|Silicon/Allwinner/Library/SunxiBootInfoLib/SunxiBootInfoLib.inf
  ArmPlatformLib|Silicon/Allwinner/Library/SunxiPlatformLib/SunxiPlatformLib.inf

  # UART: 16550 IP core (MdeModulePkg) + Allwinner variant hook
  SerialPortLib|MdeModulePkg/Library/BaseSerialPortLib16550/BaseSerialPortLib16550.inf
  PlatformHookLib|Silicon/Allwinner/Library/SunxiSerialPortHookLib/SunxiSerialPortHookLib.inf

[LibraryClasses.common.DXE_DRIVER]
  # SMBIOS serial number and UUID from the SID chip ID.
  SmbiosPlatformLib|Silicon/Allwinner/Library/SunxiSmbiosPlatformLib/SunxiSmbiosPlatformLib.inf

[LibraryClasses.common.DXE_RUNTIME_DRIVER]
  # Reset through the SoC watchdog: the vendor BL31's PSCI SYSTEM_RESET
  # hangs (see tools/fel/README.md).
  ResetSystemLib|Silicon/Allwinner/Library/SunxiWdtResetSystemLib/SunxiWdtResetSystemLib.inf
  # The SoC RTC (VCC_RTC domain), in place of the virtual one.
  RealTimeClockLib|Silicon/Allwinner/Library/SunxiRtcLib/SunxiRtcLib.inf

[LibraryClasses.common.SEC]
  PlatformPeiLib|Silicon/Allwinner/Library/SunxiPlatformPeiLib/SunxiPlatformPeiLib.inf

[PcdsFixedAtBuild.common]
  gEfiMdeModulePkgTokenSpaceGuid.PcdSerialUseMmio|TRUE
  gEfiMdeModulePkgTokenSpaceGuid.PcdSerialBaudRate|115200

[PcdsPatchableInModule.common]
  # Set from the device tree console node by SunxiSerialPortHookLib; the
  # value below is only used when the FD carries no usable device tree.
  gEfiMdeModulePkgTokenSpaceGuid.PcdSerialRegisterBase|$(SUNXI_FALLBACK_UART_BASE)
  gEfiMdeModulePkgTokenSpaceGuid.PcdSerialClockRate|$(SUNXI_UART_CLOCK)

[Components.common]
  Silicon/Allwinner/Drivers/SunxiFdtPlatformDxe/SunxiFdtPlatformDxe.inf
  Silicon/Allwinner/Drivers/SunxiWatchdogDxe/SunxiWatchdogDxe.inf
  Silicon/Allwinner/Drivers/SunxiPwmDxe/SunxiPwmDxe.inf
  Silicon/Allwinner/Drivers/SunxiScpDxe/SunxiScpDxe.inf
  Silicon/Allwinner/Drivers/SunxiDramParaDxe/SunxiDramParaDxe.inf
  Silicon/Allwinner/Application/SunxiScpTest/SunxiScpTest.inf

  # DT resource providers (SoC data comes from Sunxi*DataLib, mapped by the SoC layer)
  Silicon/Allwinner/Drivers/SunxiCcuDxe/SunxiCcuDxe.inf
  Silicon/Allwinner/Drivers/SunxiPinctrlDxe/SunxiPinctrlDxe.inf
  Silicon/Allwinner/Drivers/SunxiTwiDxe/SunxiTwiDxe.inf

  # Controllers
  Silicon/Allwinner/Drivers/SunxiSmhcDxe/SunxiSmhcDxe.inf
  Silicon/Allwinner/Drivers/SunxiCeRngDxe/SunxiCeRngDxe.inf

#
# Firmware update: one FMP device, the boot package on the boot
# medium. The board .dsc sets SUNXI_FMP_GUID (the ESRT FwClass / capsule
# ImageTypeId; one per board, since packages are board specific).
# SUNXI_FMP_CERT is the .inc that sets PcdFmpDevicePkcs7CertBufferXdr: the
# EDK II test root by default (BaseTools Pkcs7Sign TestRoot.cer); pass
# -D SUNXI_FMP_CERT=<file> for production keys. Version rule: build.sh,
# tools/sunxi_capsule.py.
#
!ifdef SUNXI_FMP_GUID
[Defines]
!ifndef SUNXI_FMP_CERT
  DEFINE SUNXI_FMP_CERT = BaseTools/Source/Python/Pkcs7Sign/TestRoot.cer.gFmpDevicePkgTokenSpaceGuid.PcdFmpDevicePkcs7CertBufferXdr.inc
!endif

# The GUID PCDs are patchable, not fixed: BaseTools does not expand a macro
# inside GUID("...") in a fixed-at-build PCD value.
[PcdsPatchableInModule.common]
  gEfiMdeModulePkgTokenSpaceGuid.PcdSystemFmpCapsuleImageTypeIdGuid|{GUID("$(SUNXI_FMP_GUID)")}

[Components.common]
  FmpDevicePkg/FmpDxe/FmpDxe.inf {
    <Defines>
      # FmpDxe ASSERTs on its default FILE_GUID: the module GUID is the
      # ESRT entry and must be unique per updatable image.
      # PcdFmpDeviceImageTypeIdGuid stays unset: FmpDxe then reports its
      # FILE_GUID (this same GUID) as the ImageTypeId.
      FILE_GUID = $(SUNXI_FMP_GUID)
    <PcdsFixedAtBuild>
      gFmpDevicePkgTokenSpaceGuid.PcdFmpDeviceImageIdName|L"Allwinner boot package"
      # Rollback refused: a capsule must be at least the running version.
      gFmpDevicePkgTokenSpaceGuid.PcdFmpDeviceBuildTimeLowestSupportedVersion|$(FIRMWARE_REVISION)
      # Locked at ReadyToBoot, not EndOfDxe: PlatformBm processes capsules
      # on disk after EndOfDxe, before any boot option runs.
      gFmpDevicePkgTokenSpaceGuid.PcdFmpDeviceLockEventGuid|{GUID(gEfiEventReadyToBootGuid)}
      !include $(SUNXI_FMP_CERT)
    <LibraryClasses>
      FmpDeviceLib|Silicon/Allwinner/Library/SunxiBootPackageFmpDeviceLib/SunxiBootPackageFmpDeviceLib.inf
      # PKCS#7 verify with MbedTLS, as in the Secure Boot modules (FV size).
      BaseCryptLib|CryptoPkg/Library/BaseCryptLibMbedTls/BaseCryptLib.inf
  }
!endif
