## @file
#  Firmware volumes shared by all boards. Modules come from three lists:
#  the board-independent ones below, $(SUNXI_SILICON_FV_MODULES) (SoC family)
#  and $(SUNXI_BOARD_FV_MODULES) (board).
#
#  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
#  SPDX-License-Identifier: GPL-2.0-or-later
##

[FV.FVMAIN_COMPACT]
FvAlignment        = 16
ERASE_POLARITY     = 1
MEMORY_MAPPED      = TRUE
STICKY_WRITE       = TRUE
LOCK_CAP           = TRUE
LOCK_STATUS        = TRUE
WRITE_DISABLED_CAP = TRUE
WRITE_ENABLED_CAP  = TRUE
WRITE_STATUS       = TRUE
WRITE_LOCK_CAP     = TRUE
WRITE_LOCK_STATUS  = TRUE
READ_DISABLED_CAP  = TRUE
READ_ENABLED_CAP   = TRUE
READ_STATUS        = TRUE
READ_LOCK_CAP      = TRUE
READ_LOCK_STATUS   = TRUE

  INF ArmPlatformPkg/PeilessSec/PeilessSec.inf

  FILE FV_IMAGE = 9E21FD93-9C72-4c15-8C4B-E77F1DB2D792 {
    SECTION GUIDED EE4E5898-3914-4259-9D6E-DC7BD79403CF PROCESSING_REQUIRED = TRUE {
      SECTION FV_IMAGE = FVMAIN
    }
  }

[FV.FvMain]
FvNameGuid         = 76ff026a-d78b-4924-9950-14eb34fcc3ed
BlockSize          = 0x40
NumBlocks          = 0         # This FV gets compressed so make it just big enough
FvAlignment        = 16
ERASE_POLARITY     = 1
MEMORY_MAPPED      = TRUE
STICKY_WRITE       = TRUE
LOCK_CAP           = TRUE
LOCK_STATUS        = TRUE
WRITE_DISABLED_CAP = TRUE
WRITE_ENABLED_CAP  = TRUE
WRITE_STATUS       = TRUE
WRITE_LOCK_CAP     = TRUE
WRITE_LOCK_STATUS  = TRUE
READ_DISABLED_CAP  = TRUE
READ_ENABLED_CAP   = TRUE
READ_STATUS        = TRUE
READ_LOCK_CAP      = TRUE
READ_LOCK_STATUS   = TRUE

  #
  # Interrupts and the timer first: otherwise every platform driver with a
  # TRUE depex is dispatched before them (ArmGicV3Dxe needs the CPU arch
  # protocol), and no timer event (e.g. SunxiWatchdogDxe feeding a watchdog
  # left running by the loader) fires until all of them are done.
  # Apriori files are dispatched in this order without depex evaluation.
  #
  APRIORI DXE {
    INF MdeModulePkg/Universal/PCD/Dxe/Pcd.inf
    INF ArmPkg/Drivers/CpuDxe/CpuDxe.inf
    INF ArmPkg/Drivers/ArmGicDxe/ArmGicV3Dxe.inf
    INF ArmPkg/Drivers/TimerDxe/TimerDxe.inf
  }

  INF MdeModulePkg/Core/Dxe/DxeMain.inf
  INF MdeModulePkg/Universal/PCD/Dxe/Pcd.inf

  #
  # Architectural protocols
  #
  INF ArmPkg/Drivers/CpuDxe/CpuDxe.inf
  INF MdeModulePkg/Core/RuntimeDxe/RuntimeDxe.inf
  INF MdeModulePkg/Universal/SecurityStubDxe/SecurityStubDxe.inf
  INF MdeModulePkg/Universal/CapsuleRuntimeDxe/CapsuleRuntimeDxe.inf
  INF MdeModulePkg/Universal/EsrtDxe/EsrtDxe.inf
  INF EmbeddedPkg/EmbeddedMonotonicCounter/EmbeddedMonotonicCounter.inf
  INF MdeModulePkg/Universal/ResetSystemRuntimeDxe/ResetSystemRuntimeDxe.inf
  INF EmbeddedPkg/RealTimeClockRuntimeDxe/RealTimeClockRuntimeDxe.inf
  INF EmbeddedPkg/MetronomeDxe/MetronomeDxe.inf
  INF MdeModulePkg/Universal/WatchdogTimerDxe/WatchdogTimer.inf
  INF MdeModulePkg/Universal/HiiDatabaseDxe/HiiDatabaseDxe.inf
  INF MdeModulePkg/Universal/Variable/RuntimeDxe/VariableRuntimeDxe.inf
  INF MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf

  #
  # Silicon (SoC family) and board modules
  #
!include $(SUNXI_SILICON_FV_MODULES)
!include $(SUNXI_BOARD_FV_MODULES)

  #
  # Console
  #
  INF MdeModulePkg/Universal/SerialDxe/SerialDxe.inf
  INF MdeModulePkg/Universal/Console/ConPlatformDxe/ConPlatformDxe.inf
  INF MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitterDxe.inf
  INF MdeModulePkg/Universal/Console/GraphicsConsoleDxe/GraphicsConsoleDxe.inf
  INF MdeModulePkg/Universal/Console/TerminalDxe/TerminalDxe.inf

  #
  # Storage stack
  #
  INF MdeModulePkg/Bus/Pci/NonDiscoverablePciDeviceDxe/NonDiscoverablePciDeviceDxe.inf
  INF MdeModulePkg/Bus/Scsi/ScsiBusDxe/ScsiBusDxe.inf
  INF MdeModulePkg/Bus/Scsi/ScsiDiskDxe/ScsiDiskDxe.inf
  INF Silicon/Common/Drivers/SdMmcPassThruDxe/SdMmcPassThruDxe.inf
  INF MdeModulePkg/Bus/Sd/SdDxe/SdDxe.inf
  INF MdeModulePkg/Bus/Sd/EmmcDxe/EmmcDxe.inf
  INF MdeModulePkg/Universal/Disk/DiskIoDxe/DiskIoDxe.inf
  INF MdeModulePkg/Universal/Disk/PartitionDxe/PartitionDxe.inf
  INF MdeModulePkg/Universal/Disk/UnicodeCollation/EnglishDxe/EnglishDxe.inf
  INF MdeModulePkg/Universal/Disk/RamDiskDxe/RamDiskDxe.inf
  INF FatPkg/EnhancedFatDxe/Fat.inf

  #
  # UEFI variables in OP-TEE StMM: after the storage stack, which
  # OpteeStmmDxe connects for the raw area before StMM reads the store.
  # VariableRuntimeDxe above is the RAM fallback (only without StMM).
  #
  INF Silicon/Common/Drivers/OpteeStmmDxe/OpteeStmmDxe.inf
  INF MdeModulePkg/Universal/Variable/RuntimeDxe/VariableSmmRuntimeDxe.inf

  #
  # Measured boot: after the storage stack, which Tcg2Dxe connects for the
  # fTPM NV raw area (Tpm2DeviceLibOpteeCrb depex, OpteeSuppStartFromDt).
  #
  INF SecurityPkg/Tcg/Tcg2Dxe/Tcg2Dxe.inf

  #
  # USB host stack
  #
  INF MdeModulePkg/Bus/Pci/XhciDxe/XhciDxe.inf
  INF MdeModulePkg/Bus/Pci/EhciDxe/EhciDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbBusDxe/UsbBusDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbMassStorageDxe/UsbMassStorageDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbKbDxe/UsbKbDxe.inf

  #
  # Android Fastboot
  #
  INF EmbeddedPkg/Drivers/AndroidFastbootTransportUsbDxe/FastbootTransportUsbDxe.inf
  INF Platform/Common/Drivers/FastbootPlatformDxe/FastbootPlatformDxe.inf
  INF EmbeddedPkg/Application/AndroidFastboot/AndroidFastbootApp.inf

  #
  # USB storage device (UMS / UAS)
  #
  INF Silicon/Common/Drivers/UsbStorageDeviceDxe/UsbStorageDeviceDxe.inf
  INF Platform/Common/Application/UsbStorageDeviceApp/UsbStorageDeviceApp.inf

  #
  # Firmware tables (SMBIOS /smbios comes from the board device tree)
  #
  INF MdeModulePkg/Universal/SmbiosDxe/SmbiosDxe.inf
  INF Silicon/Common/Drivers/SmbiosDtDxe/SmbiosDtDxe.inf
  INF MdeModulePkg/Universal/Acpi/AcpiTableDxe/AcpiTableDxe.inf
  #
  # AcpiDtDxe is in the FV. Build with -D ACPI_DT_DXE_ON_DISK to leave it
  # out: the boot manager then starts \EFI\edk2-sunxi\AcpiDtDxe.efi from the
  # SD card or another disk, so the ACPI generator can be updated without
  # reflashing. With it in the FV a disk copy backs off (the first instance
  # generates), so a disk copy only matters for an ACPI_DT_DXE_ON_DISK build.
  #
!ifndef ACPI_DT_DXE_ON_DISK
  INF Silicon/Common/Drivers/AcpiDtDxe/AcpiDtDxe.inf
!endif

  #
  # BDS, setup UI and Shell
  #
  INF MdeModulePkg/Universal/BdsDxe/BdsDxe.inf
  INF MdeModulePkg/Universal/DisplayEngineDxe/DisplayEngineDxe.inf
  INF MdeModulePkg/Universal/SetupBrowserDxe/SetupBrowserDxe.inf
  INF MdeModulePkg/Universal/DriverHealthManagerDxe/DriverHealthManagerDxe.inf
  INF MdeModulePkg/Universal/MemoryTest/NullMemoryTestDxe/NullMemoryTestDxe.inf
  INF MdeModulePkg/Application/UiApp/UiApp.inf
  INF MdeModulePkg/Application/BootManagerMenuApp/BootManagerMenuApp.inf
  INF SecurityPkg/VariableAuthenticated/SecureBootConfigDxe/SecureBootConfigDxe.inf
  INF SecurityPkg/VariableAuthenticated/SecureBootDefaultKeysDxe/SecureBootDefaultKeysDxe.inf
  INF SecurityPkg/EnrollFromDefaultKeysApp/EnrollFromDefaultKeysApp.inf

  #
  # Secure Boot default keys (see Platform/Common/SecureBootKeys/README.md): published as
  # PKDefault/KEKDefault/dbDefault, enrolled only on request.
  #
  FILE FREEFORM = 85254EA7-4759-4fc4-82D4-5EED5FB0A4A0 {   # gDefaultPKFileGuid
    SECTION RAW = Platform/Common/SecureBootKeys/PK-ClassFunSunxiPlatformKey.cer
  }
  FILE FREEFORM = 6F64916E-9F7A-4C35-B952-CD041EFB05A3 {   # gDefaultKEKFileGuid
    SECTION RAW = Platform/Common/SecureBootKeys/MicCorKEKCA2011.cer
    SECTION RAW = Platform/Common/SecureBootKeys/MicCorKEK2KCA2023.cer
    SECTION RAW = Platform/Common/SecureBootKeys/ClassFunRootCA.cer
  }
  FILE FREEFORM = C491D352-7623-4843-ACCC-2791A7574421 {   # gDefaultdbFileGuid
    SECTION RAW = Platform/Common/SecureBootKeys/MicWinProPCA2011.cer
    SECTION RAW = Platform/Common/SecureBootKeys/WindowsUEFICA2023.cer
    SECTION RAW = Platform/Common/SecureBootKeys/MicCorUEFCA2011.cer
    SECTION RAW = Platform/Common/SecureBootKeys/MicrosoftUEFICA2023.cer
    SECTION RAW = Platform/Common/SecureBootKeys/MicrosoftOptionROMUEFICA2023.cer
    SECTION RAW = Platform/Common/SecureBootKeys/ClassFunRootCA.cer
  }

  INF ShellPkg/Application/Shell/Shell.inf

!include Platform/Common/PlatformRules.fdf.inc
