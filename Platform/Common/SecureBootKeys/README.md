# Secure Boot default keys

Public certificates only (DER). The firmware ships them as the default
keys in the FD (`PlatformCommon.fdf.inc`, RAW sections of the
gDefaultPKFileGuid / gDefaultKEKFileGuid / gDefaultdbFileGuid files).
`SecureBootDefaultKeysDxe` publishes them as `PKDefault`, `KEKDefault` and
`dbDefault`.

A board without enrolled keys starts in Setup Mode. The firmware does
not enroll these certificates automatically or remove existing keys.
Review the trust granted by each entry before enrolling. The default
set has no revocation database (dbx). For a managed deployment, use
your own key policy and an up-to-date revocation list.

The defaults can be enrolled through either of the following options.

- UiApp > Device Manager > Secure Boot Configuration > Reset Secure Boot Keys
- the Shell application `EnrollFromDefaultKeysApp` (in the FD, scriptable
  over the serial console)

Enrolling the PK turns Secure Boot on. To leave it again, delete the PK in
Secure Boot Configuration (Custom Mode).

| Variable | Certificate | SHA-1 thumbprint |
|---|---|---|
| PK | ClassFun Sunxi Platform Key (`PK-ClassFunSunxiPlatformKey.cer`, created 2026-12-17, RSA 2048, until 2056) | 13519f4ce7c1722e1b4923777b9b69811b8300bc |
| KEK | Microsoft Corporation KEK CA 2011 (`MicCorKEKCA2011.cer`) | 31590bfd89c9d74ed087dfac66334b3931254b30 |
| KEK | Microsoft Corporation KEK 2K CA 2023 (`MicCorKEK2KCA2023.cer`) | 459ab6fb5e284d272d5e3e6abc8ed663829d632b |
| KEK | ClassFun Root CA (`ClassFunRootCA.cer`) | a31d9953d038462f81914465678a713e9e5abe81 |
| db | Microsoft Windows Production PCA 2011 (`MicWinProPCA2011.cer`) | 580a6f4cc4e4b669b9ebdc1b2b3e087b80d0678d |
| db | Windows UEFI CA 2023 (`WindowsUEFICA2023.cer`) | 45a0fa32604773c82433c3b7d59e7466b3ac0c67 |
| db | Microsoft Corporation UEFI CA 2011 (`MicCorUEFCA2011.cer`, third party) | 46def63b5ce61cf8ba0de2e6639c1019d0ed14f3 |
| db | Microsoft UEFI CA 2023 (`MicrosoftUEFICA2023.cer`, third party) | b5eeb4a6706048073f0ed296e7f580a790b59eaa |
| db | Microsoft Option ROM UEFI CA 2023 (`MicrosoftOptionROMUEFICA2023.cer`) | 3fb39e2b8bd183bf9e4594e72183ca60afcd4277 |
| db | ClassFun Root CA (`ClassFunRootCA.cer`) | a31d9953d038462f81914465678a713e9e5abe81 |
| dbx | No default entries | |

Sources:

- The Microsoft certificates were downloaded on 2026-12-17 from the
  go.microsoft.com links in Microsoft's "Windows Secure Boot Key Creation
  and Management Guidance" (LinkId 321185, 321192, 321194, 2239775,
  2239776, 2239872, 2284009).
- The ClassFun Root CA issues the project's driver signing certificate.
  Including this CA in db allows firmware to load EFI images signed by
  a certificate it issues. Including it in KEK grants authority to
  authorize changes to db and dbx.
- Only the public platform certificate is included. Its private key is
  outside the repository.

## Windows boot compatibility

UEFI Secure Boot and Windows kernel driver signing are separate checks.
Before enrolling or replacing keys, verify that the installed Windows
boot policy and all boot-critical drivers will still be trusted. Have a
local recovery path available.

An A7Z with a signed Windows App Control policy tied to the previous
platform key failed to start after a firmware change. Windows rejected
the UFS driver with status `0xc0000428` and the boot manager shut down the
board. Keep the matching firmware, certificates and recovery media
available when migrating a system with such a policy.
