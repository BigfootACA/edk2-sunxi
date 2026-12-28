# SPDX-License-Identifier: GPL-2.0-or-later
"""Host parity verification for Radxa Cubie A7Z, CM-A7, Cubie A7A and AcpiDtDxe.

Compiles all three A733 board UEFI device trees with cpp + dtc and checks
cross-board firmware/ACPI invariants alongside static regression checks on
AcpiDtDxe drivers.
"""

from __future__ import annotations

import pathlib
import re
import shutil
import struct
import subprocess
import tempfile
import unittest


REPO_ROOT = pathlib.Path(__file__).resolve().parents[5]
ACPI_DRIVERS_DIR = REPO_ROOT / "Silicon" / "Common" / "Drivers" / "AcpiDtDxe" / "Drivers"

DT_INCLUDE_DIRS = [
    REPO_ROOT / "Platform" / "Common" / "DeviceTree",
    REPO_ROOT / "devicetree" / "vendor" / "include",
    REPO_ROOT / "devicetree" / "vendor" / "sun60iw2p1",
    REPO_ROOT / "Silicon" / "Allwinner" / "Include",
    REPO_ROOT / "Silicon" / "Allwinner" / "Sun60i" / "A733" / "DeviceTree",
    REPO_ROOT / "Silicon" / "Common" / "Include",
]

BOARDS = {
    "a7z": {
        "dir": REPO_ROOT / "Platform" / "Radxa" / "CubieA7Z",
        "dts": REPO_ROOT / "Platform" / "Radxa" / "CubieA7Z" / "DeviceTree" / "radxa-cubie-a7z-uefi.dts",
        "dsc": REPO_ROOT / "Platform" / "Radxa" / "CubieA7Z" / "CubieA7Z.dsc",
        "fdf": REPO_ROOT / "Platform" / "Radxa" / "CubieA7Z" / "CubieA7Z.Modules.fdf.inc",
        "product": "Cubie A7Z",
        "compat": "radxa,cubie-a7z",
        "ufs_enabled": True,
        "sdc2_enabled": False,
        "rawfs_target_compat": "allwinner,sunxi-ufs-v0",
        "tcpci": True,
        "passive_trip": True,
        "gpadc_max_channels": 4,
        "s_twi1_uid": 1,
        "gmac_enabled": False,
    },
    "cma7": {
        "dir": REPO_ROOT / "Platform" / "Radxa" / "CMA7",
        "dts": REPO_ROOT / "Platform" / "Radxa" / "CMA7" / "DeviceTree" / "radxa-cm-a7-uefi.dts",
        "dsc": REPO_ROOT / "Platform" / "Radxa" / "CMA7" / "CMA7.dsc",
        "fdf": REPO_ROOT / "Platform" / "Radxa" / "CMA7" / "CMA7.Modules.fdf.inc",
        "product": "CM-A7",
        "compat": "radxa,cm-a7",
        "ufs_enabled": True,
        "sdc2_enabled": True,
        "rawfs_target_compat": "allwinner,sunxi-mmc-v4p6x",
        "tcpci": False,
        "passive_trip": False,
        "gpadc_max_channels": 7,
        "s_twi1_uid": 1,
        "gmac_enabled": True,
    },
    "a7a": {
        "dir": REPO_ROOT / "Platform" / "Radxa" / "CubieA7A",
        "dts": REPO_ROOT / "Platform" / "Radxa" / "CubieA7A" / "DeviceTree" / "radxa-cubie-a7a-uefi.dts",
        "dsc": REPO_ROOT / "Platform" / "Radxa" / "CubieA7A" / "CubieA7A.dsc",
        "fdf": REPO_ROOT / "Platform" / "Radxa" / "CubieA7A" / "CubieA7A.Modules.fdf.inc",
        "product": "Cubie A7A",
        "compat": "radxa,cubie-a7a",
        "ufs_enabled": True,
        "sdc2_enabled": True,
        "rawfs_target_compat": "allwinner,sunxi-ufs-v0",
        "tcpci": False,
        "passive_trip": True,
        "gpadc_max_channels": 7,
        "s_twi1_uid": 2,
        "gmac_enabled": True,
    },
}

FDT_MAGIC = 0xD00DFEED
FDT_BEGIN_NODE = 1
FDT_END_NODE = 2
FDT_PROP = 3
FDT_NOP = 4
FDT_END = 9


class FdtNode:
    """Minimal FDT node representation parsed directly from compiled DTB bytes."""

    def __init__(self, name: str, path: str, parent: FdtNode | None) -> None:
        self.name = name
        self.path = path
        self.parent = parent
        self.props: dict[str, bytes] = {}
        self.children: list[FdtNode] = []

    def u32s(self, name: str) -> list[int]:
        raw = self.props[name]
        if len(raw) % 4 != 0:
            raise AssertionError(f"{self.path}/{name}: non-cell length {len(raw)}")
        return list(struct.unpack(f">{len(raw) // 4}I", raw))

    def strings(self, name: str) -> list[str]:
        raw = self.props[name]
        if not raw.endswith(b"\x00"):
            raise AssertionError(f"{self.path}/{name}: missing NUL terminator")
        return [s.decode("ascii") for s in raw[:-1].split(b"\x00")]

    def string(self, name: str) -> str:
        return self.strings(name)[0]

    def is_enabled(self) -> bool:
        if "status" not in self.props:
            return True
        status = self.string("status")
        return status in ("okay", "ok")

    def compat_list(self) -> list[str]:
        return self.strings("compatible") if "compatible" in self.props else []

    def reg_base(self) -> int:
        # Address cells are 2 under /soc and / on A733.
        cells = self.u32s("reg")
        return (cells[0] << 32) | cells[1]


class FdtTree:
    """Minimal FDT v17 binary parser for host verification."""

    def __init__(self, blob: bytes) -> None:
        magic, totalsize, off_struct, off_strings, _, _, _, _, _, size_struct = struct.unpack_from(
            ">10I", blob, 0
        )
        if magic != FDT_MAGIC or totalsize > len(blob):
            raise AssertionError(f"Invalid DTB header: magic=0x{magic:08x}")

        self.nodes: list[FdtNode] = []
        self.by_path: dict[str, FdtNode] = {}
        self.by_phandle: dict[int, FdtNode] = {}

        pos = off_struct
        end = off_struct + size_struct
        stack: list[FdtNode] = []

        while pos < end:
            (token,) = struct.unpack_from(">I", blob, pos)
            pos += 4
            if token == FDT_BEGIN_NODE:
                nul = blob.index(b"\x00", pos)
                name = blob[pos:nul].decode("ascii")
                pos = (nul + 1 + 3) & ~3
                parent = stack[-1] if stack else None
                if parent is None:
                    path = "/"
                elif parent.path == "/":
                    path = f"/{name}"
                else:
                    path = f"{parent.path}/{name}"
                node = FdtNode(name, path, parent)
                if parent is not None:
                    parent.children.append(node)
                self.nodes.append(node)
                self.by_path[path] = node
                stack.append(node)
            elif token == FDT_END_NODE:
                node = stack.pop()
                if "phandle" in node.props:
                    self.by_phandle[node.u32s("phandle")[0]] = node
            elif token == FDT_PROP:
                prop_len, nameoff = struct.unpack_from(">II", blob, pos)
                pos += 8
                val = blob[pos : pos + prop_len]
                pos = (pos + prop_len + 3) & ~3
                nul = blob.index(b"\x00", off_strings + nameoff)
                prop_name = blob[off_strings + nameoff : nul].decode("ascii")
                stack[-1].props[prop_name] = val
            elif token == FDT_NOP:
                continue
            elif token == FDT_END:
                break
            else:
                raise AssertionError(f"Unknown FDT token {token} at 0x{pos - 4:x}")

    def find_by_compat(self, compat: str, *, enabled_only: bool = False) -> list[FdtNode]:
        out = []
        for node in self.nodes:
            if compat in node.compat_list():
                if not enabled_only or node.is_enabled():
                    out.append(node)
        return out


def compile_board_dtb(dts_path: pathlib.Path, out_dir: pathlib.Path) -> FdtTree:
    cpp_bin = shutil.which("cpp")
    dtc_bin = shutil.which("dtc")
    if not cpp_bin or not dtc_bin:
        raise unittest.SkipTest("cpp and dtc are required for DTB parity tests")

    pre_path = out_dir / f"{dts_path.stem}.pre.dts"
    dtb_path = out_dir / f"{dts_path.stem}.dtb"

    cpp_cmd = [cpp_bin, "-nostdinc", "-undef", "-x", "assembler-with-cpp", "-P"]
    for inc in DT_INCLUDE_DIRS:
        cpp_cmd.extend(["-I", str(inc)])
    cpp_cmd.extend(["-I", str(dts_path.parent), str(dts_path), "-o", str(pre_path)])

    res = subprocess.run(cpp_cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise AssertionError(f"cpp failed for {dts_path}:\n{res.stderr}")

    dtc_cmd = [dtc_bin, "-@", "-I", "dts", "-O", "dtb", "-o", str(dtb_path), str(pre_path)]
    res = subprocess.run(dtc_cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise AssertionError(f"dtc failed for {dts_path}:\n{res.stderr}")

    return FdtTree(dtb_path.read_bytes())


class BoardParityTests(unittest.TestCase):
    """Cross-board parity tests for Radxa Cubie A7Z, CM-A7, and Cubie A7A."""

    trees: dict[str, FdtTree] = {}
    _tmpdir: tempfile.TemporaryDirectory[str] | None = None

    @classmethod
    def setUpClass(cls) -> None:
        cls._tmpdir = tempfile.TemporaryDirectory(prefix="a733_parity_")
        out_dir = pathlib.Path(cls._tmpdir.name)
        cls.trees = {
            name: compile_board_dtb(cfg["dts"], out_dir)
            for name, cfg in BOARDS.items()
        }

    @classmethod
    def tearDownClass(cls) -> None:
        if cls._tmpdir is not None:
            cls._tmpdir.cleanup()

    def test_root_identity_and_smbios_parity(self) -> None:
        for name, cfg in BOARDS.items():
            with self.subTest(board=name):
                tree = self.trees[name]
                root = tree.by_path["/"]
                self.assertIn("allwinner,sun60i-a733", root.compat_list())
                self.assertIn(cfg["compat"], root.compat_list())

                smbios = tree.by_path["/smbios"]
                self.assertEqual(smbios.u32s("version"), [3, 8, 0])
                t1 = tree.by_path["/smbios/table@1"]
                t2 = tree.by_path["/smbios/table@2"]
                t3 = tree.by_path["/smbios/table@3"]
                t4 = tree.by_path["/smbios/table@4"]
                self.assertEqual(t1.string("manufacturer"), "Radxa")
                self.assertEqual(t1.string("product-name"), cfg["product"])
                self.assertEqual(t2.string("manufacturer"), "Radxa")
                self.assertEqual(t2.string("product-name"), cfg["product"])
                self.assertEqual(t3.string("manufacturer"), "Radxa")
                self.assertEqual(t4.u32s("type"), [4])

    def test_memory_and_optee_layout_parity(self) -> None:
        for name, cfg in BOARDS.items():
            with self.subTest(board=name):
                tree = self.trees[name]
                mem = tree.by_path["/memory@40000000"]
                self.assertEqual(mem.reg_base(), 0x40000000)

                shm = tree.by_path["/reserved-memory/optee-shm@49000000"]
                self.assertEqual(shm.u32s("reg"), [0, 0x49000000, 0, 0x00200000])
                self.assertIn("no-map", shm.props)

                tpm = tree.by_path["/firmware/optee/tpm@49000000"]
                self.assertEqual(tpm.compat_list(), ["edk2-sunxi,optee-ftpm-crb"])
                self.assertEqual(tpm.u32s("reg"), [0, 0x49000000, 0, 0x3000])
                self.assertEqual(tpm.u32s("arm,smc-id"), [0x3200F100])

                rawfs = tree.by_path["/firmware/optee/rawfs"]
                self.assertEqual(rawfs.compat_list(), ["edk2-sunxi,optee-rawfs"])
                self.assertEqual(rawfs.u32s("offset"), [0, 0x00F80000])
                self.assertEqual(rawfs.u32s("size"), [0, 0x00080000])
                storage_ph = rawfs.u32s("storage")[0]
                storage_node = tree.by_phandle[storage_ph]
                self.assertIn(cfg["rawfs_target_compat"], storage_node.compat_list())

    def test_gic_maintenance_and_mbi_range_parity(self) -> None:
        for name in BOARDS:
            with self.subTest(board=name):
                tree = self.trees[name]
                gics = tree.find_by_compat("arm,gic-v3")
                self.assertEqual(len(gics), 1)
                gic = gics[0]
                self.assertEqual(gic.u32s("interrupts"), [1, 9, 4])
                self.assertEqual(gic.u32s("mbi-ranges"), [248, 40])
                self.assertEqual(gic.u32s("mbi-alias"), [0, 0x03400000])

                # Ensure no device SPI collides with the PCIe MBI range [248, 287].
                gic_ph = gic.u32s("phandle")[0]
                for node in tree.nodes:
                    if node is gic or "interrupts" not in node.props:
                        continue
                    parent = node.parent
                    int_parent = None
                    while parent is not None:
                        if "interrupt-parent" in parent.props:
                            int_parent = parent.u32s("interrupt-parent")[0]
                            break
                        parent = parent.parent
                    if "interrupt-parent" in node.props:
                        int_parent = node.u32s("interrupt-parent")[0]
                    if int_parent != gic_ph:
                        continue
                    cells = node.u32s("interrupts")
                    for idx in range(0, len(cells) - 2, 3):
                        irq_type, irq_num, _ = cells[idx : idx + 3]
                        if irq_type == 0:
                            self.assertFalse(
                                248 <= irq_num < 288,
                                f"{name}: {node.path} SPI {irq_num} overlaps GIC MBI range 248..287",
                            )

    def test_gpadc_channels_within_hardware_limit(self) -> None:
        for name, cfg in BOARDS.items():
            with self.subTest(board=name):
                tree = self.trees[name]
                gpadcs = tree.find_by_compat("allwinner,sunxi-gpadc-v101")
                self.assertGreaterEqual(len(gpadcs), 1)
                gpadc0 = gpadcs[0]
                ch_num = gpadc0.u32s("channel_num")[0]
                ch_sel = gpadc0.u32s("channel_select")[0]
                ch_data = gpadc0.u32s("channel_data_select")[0]
                self.assertEqual(ch_num, cfg["gpadc_max_channels"])
                self.assertLessEqual(ch_num, 7)
                expected_mask = (1 << ch_num) - 1
                self.assertEqual(ch_sel, expected_mask)
                self.assertEqual(ch_data, expected_mask)

    def test_storage_rtc_serdes_and_gmac_parity(self) -> None:
        for name, cfg in BOARDS.items():
            with self.subTest(board=name):
                tree = self.trees[name]

                ufs_nodes = tree.find_by_compat("allwinner,sunxi-ufs-v0")
                self.assertEqual(len(ufs_nodes), 1)
                self.assertEqual(ufs_nodes[0].is_enabled(), cfg["ufs_enabled"])

                emmc_nodes = tree.find_by_compat("allwinner,sunxi-mmc-v4p6x")
                self.assertEqual(len(emmc_nodes), 1)
                self.assertEqual(emmc_nodes[0].is_enabled(), cfg["sdc2_enabled"])

                rtcs = tree.find_by_compat("allwinner,rtc-v201")
                self.assertEqual(len(rtcs), 1)
                self.assertTrue(rtcs[0].is_enabled())

                serdes_nodes = tree.find_by_compat("allwinner,cadence-combophy")
                self.assertEqual(len(serdes_nodes), 1)
                serdes = serdes_nodes[0]
                self.assertEqual(
                    serdes.strings("clock-names"),
                    [
                        "serdes-clk",
                        "dcxo-serdes0-clk",
                        "dcxo-serdes1-clk",
                        "usb3-pipe-ccu",
                        "pcie-aux",
                        "pcie-axi-slv",
                    ],
                )
                self.assertEqual(serdes.u32s("assigned-clock-rates"), [400000000])
                self.assertEqual(serdes.strings("reset-names"), ["serdes-reset", "pcie-pwrup", "pcie"])
                self.assertIn("power-domains", serdes.props)

                chosen = tree.by_path["/chosen"]
                udc = tree.by_phandle[chosen.u32s("allwinner,usb-device")[0]]
                self.assertIn("phys", udc.props)
                usb0_phy = tree.by_phandle[udc.u32s("phys")[0]]
                self.assertIn("allwinner,sunxi-otg-phy", usb0_phy.compat_list())

                gmaks = tree.find_by_compat("allwinner,sunxi-gmac-210", enabled_only=True)
                self.assertEqual(len(gmaks) > 0, cfg["gmac_enabled"])

                for zone in ("/thermal-zones/cpul_thermal_zone", "/thermal-zones/cpub_thermal_zone"):
                    tz = tree.by_path[zone]
                    self.assertEqual("edk2,use-passive-trip" in tz.props, cfg["passive_trip"])

    def test_twi_dispatch_order_and_pep_uid_contract(self) -> None:
        for name, cfg in BOARDS.items():
            with self.subTest(board=name):
                tree = self.trees[name]
                enabled_twis = tree.find_by_compat("allwinner,sunxi-twi-v101", enabled_only=True)
                s_twi1_uids = [
                    uid for uid, node in enumerate(enabled_twis) if node.reg_base() == 0x07084000
                ]
                self.assertEqual(s_twi1_uids, [cfg["s_twi1_uid"]])

    def test_board_dsc_and_fdf_parity(self) -> None:
        soc_dsc = (REPO_ROOT / "Silicon" / "Allwinner" / "Sun60i" / "Sun60i.dsc.inc").read_text(encoding="utf-8")
        self.assertRegex(soc_dsc, r"PcdSystemMemoryBase\|0x40000000")
        self.assertRegex(soc_dsc, r"PcdSystemMemorySize\|0x20000000")
        for name, cfg in BOARDS.items():
            with self.subTest(board=name):
                dsc_text = cfg["dsc"].read_text(encoding="utf-8")
                fdf_text = cfg["fdf"].read_text(encoding="utf-8")
                self.assertIn("Silicon/Allwinner/Sun60i/A733/A733.dsc.inc", dsc_text)
                self.assertIn("Silicon/Allwinner/Sun60i/A733/A733.fdf", dsc_text)
                self.assertIn("AxpRegulatorDxe.inf", dsc_text)
                self.assertIn("AxpRegulatorDxe.inf", fdf_text)
                self.assertIn("Platform/Radxa/Overlays/RadxaOverlays.fdf.inc", fdf_text)
                self.assertEqual("TcpciDxe.inf" in dsc_text, cfg["tcpci"])
                self.assertEqual("TcpciDxe.inf" in fdf_text, cfg["tcpci"])


class AcpiDtDxeRegressionTests(unittest.TestCase):
    """Static regression guards for AcpiDtDxe parity fixes."""

    def test_twi_pep_uid_guard_and_gt911_hygiene(self) -> None:
        src = (ACPI_DRIVERS_DIR / "SunxiTwi.c").read_text(encoding="utf-8")
        self.assertIn("if (Uid != Profile->Bit)", src)
        self.assertIn("mGt911Count = 0;", src)
        self.assertIn(".Begin      = TwiBegin,", src)
        self.assertIn("UINT64 BusHz, InputHz = 0;", src)
        self.assertIn("(Pid[0] == '9')", src)
        self.assertIn('DsdtDeviceName (Name, "TCH", "TC", TouchIndex)', src)

    def test_gmac_ccu_gate_before_mmio_probe(self) -> None:
        src = (ACPI_DRIVERS_DIR / "SunxiGmac.c").read_text(encoding="utf-8")
        self.assertIn("SUN60IW2_GMAC0_BGR", src)
        self.assertIn("SUN60IW2_GMAC1_BGR", src)
        self.assertIn("BIT17 | BIT16 | BIT0", src)
        gate_pos = src.index("GmacCcuClocked (Fdt, Base)")
        mmio_pos = src.index("MmioRead32 ((UINTN)Base + EQOS_MAC_VERSION)")
        self.assertLess(gate_pos, mmio_pos)
        self.assertIn("GmacGetStringProp", src)

    def test_vin_camera_hardening(self) -> None:
        src = (ACPI_DRIVERS_DIR / "SunxiVin.c").read_text(encoding="utf-8")
        self.assertIn("AcpiDtNodeByAlias (Fdt, SymName)", src)
        self.assertIn("unsupported sensor0_mname", src)
        self.assertIn("VinRegValid", src)
        self.assertIn("PwdnPin <= MAX_UINT16", src)
        self.assertIn("ResetPin <= MAX_UINT16", src)
        self.assertIn('"mclk0-sleep"', src)

    def test_display_handoff_rev2_logging_and_bounds(self) -> None:
        src = (ACPI_DRIVERS_DIR / "SunxiDisplay.c").read_text(encoding="utf-8")
        self.assertIn("Size > MAX_UINT32 - Base", src)
        self.assertIn("(Handoff->Revision >= DISPLAY_HANDOFF_REVISION_V2) ? Handoff->Capabilities : 0", src)
        self.assertIn("(Handoff->Revision >= DISPLAY_HANDOFF_REVISION_V2) ? Handoff->ReferenceClockHz : 0", src)

    def test_ufs_presence_check_without_dt_mutation(self) -> None:
        src = (ACPI_DRIVERS_DIR / "Ufs.c").read_text(encoding="utf-8")
        self.assertIn("gEfiUfsDeviceConfigProtocolGuid", src)
        self.assertIn("gEdkiiUfsHostControllerProtocolGuid", src)
        self.assertNotIn("fdt_setprop", src)
        self.assertIn("if (Handles != NULL)", src)


if __name__ == "__main__":
    unittest.main()
