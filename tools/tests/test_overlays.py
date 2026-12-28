# SPDX-License-Identifier: GPL-2.0-or-later
"""Host tests for Radxa runtime .dtbo overlays, FdtOverlayLib, and FdtOverlayDxe."""

import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
OVERLAY_DIR = ROOT / "Platform/Radxa/Overlays"
OVERLAY_FDF = OVERLAY_DIR / "RadxaOverlays.fdf.inc"

BOARDS = {
    "radxa-cubie-a7a": ROOT / "Platform/Radxa/CubieA7A/DeviceTree/radxa-cubie-a7a-uefi.dts",
    "radxa-cubie-a7z": ROOT / "Platform/Radxa/CubieA7Z/DeviceTree/radxa-cubie-a7z-uefi.dts",
    "radxa-cm-a7": ROOT / "Platform/Radxa/CMA7/DeviceTree/radxa-cm-a7-uefi.dts",
}

FDT_PADDING_BYTES = 256 * 1024

HAS_DT_TOOLS = all(
    shutil.which(t) is not None for t in ("cpp", "dtc", "fdtoverlay", "fdtget")
)
HAS_HOST_C_LIBFDT = (
    shutil.which("gcc") is not None
    and pathlib.Path("/usr/include/libfdt.h").is_file()
)

UEFI_SHIMS = {
    "Uefi.h": """
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#define IN
#define OUT
#define OPTIONAL
#define CONST const
#define STATIC static
#define EFIAPI
typedef void VOID;
typedef char CHAR8;
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef int32_t INT32;
typedef size_t UINTN;
typedef bool BOOLEAN;
#define TRUE true
#define FALSE false
typedef int EFI_STATUS;
#define EFI_SUCCESS           0
#define EFI_INVALID_PARAMETER 2
#define EFI_OUT_OF_RESOURCES  9
#define EFI_NOT_FOUND         14
#define EFI_DEVICE_ERROR      7
""",
    "Uefi/UefiBaseType.h": '#include <Uefi.h>\n',
    "Library/BaseLib.h": """
#pragma once
#include <string.h>
#include <Uefi.h>
static inline UINTN AsciiStrLen(const CHAR8 *s) { return strlen(s); }
static inline UINTN AsciiStrnLenS(const CHAR8 *s, UINTN m) {
  UINTN n = 0;
  if (s == NULL) return 0;
  while (n < m && s[n] != 0) n++;
  return n;
}
static inline int AsciiStrCmp(const CHAR8 *a, const CHAR8 *b) { return strcmp(a, b); }
static inline int AsciiStrnCmp(const CHAR8 *a, const CHAR8 *b, UINTN n) { return strncmp(a, b, n); }
static inline const CHAR8 *AsciiStrStr(const CHAR8 *h, const CHAR8 *n) { return strstr(h, n); }
static inline UINT64 DivU64x32(UINT64 a, UINT32 b) { return a / b; }
""",
    "Library/BaseMemoryLib.h": """
#pragma once
#include <string.h>
#include <Uefi.h>
static inline VOID *CopyMem(VOID *dst, CONST VOID *src, UINTN len) { return memcpy(dst, src, len); }
""",
    "Library/DebugLib.h": """
#pragma once
#define DEBUG_ERROR 0
#define DEBUG_WARN  0
#define DEBUG_INFO  0
#define DEBUG(Expression) do { } while (0)
""",
    "Library/MemoryAllocationLib.h": """
#pragma once
#include <stdlib.h>
#include <string.h>
#include <Uefi.h>
static inline VOID *AllocateCopyPool(UINTN sz, CONST VOID *buf) {
  VOID *p = malloc(sz);
  if (p != NULL) memcpy(p, buf, sz);
  return p;
}
static inline VOID FreePool(VOID *p) { free(p); }
""",
    "Library/FdtLib.h": """
#pragma once
#include <libfdt.h>
#include <Uefi.h>
typedef struct fdt_header FDT_HEADER;
static inline INT32 FdtCheckHeader(CONST VOID *fdt) { return fdt_check_header(fdt); }
static inline UINT32 FdtTotalSize(CONST VOID *fdt) { return fdt_totalsize(fdt); }
static inline CONST VOID *FdtGetProp(CONST VOID *fdt, INT32 off, CONST CHAR8 *name, INT32 *len) {
  return fdt_getprop(fdt, off, name, len);
}
static inline int FdtStringListContains(CONST CHAR8 *list, INT32 len, CONST CHAR8 *s) {
  return fdt_stringlist_contains(list, len, s);
}
""",
}


def _fdtget_raw(dtb: pathlib.Path, node: str, prop: str):
    r = subprocess.run(
        ["fdtget", "-t", "bx", str(dtb), node, prop],
        capture_output=True,
        text=True,
    )
    if r.returncode != 0:
        return None
    tokens = r.stdout.strip().split()
    return bytes(int(x, 16) for x in tokens)


def _fdtget_strs(dtb: pathlib.Path, node: str, prop: str):
    raw = _fdtget_raw(dtb, node, prop)
    if raw is None:
        return None
    return [s.decode("ascii") for s in raw.rstrip(b"\x00").split(b"\x00") if s]


def _fdtget_u32s(dtb: pathlib.Path, node: str, prop: str):
    r = subprocess.run(
        ["fdtget", "-t", "x", str(dtb), node, prop],
        capture_output=True,
        text=True,
    )
    if r.returncode != 0:
        return None
    return [int(x, 16) for x in r.stdout.strip().split()]


def _compile_board_dtb(dts: pathlib.Path, out_dtb: pathlib.Path):
    cpp = subprocess.run(
        [
            "cpp",
            "-nostdinc",
            "-undef",
            "-x",
            "assembler-with-cpp",
            "-I",
            str(ROOT / "devicetree/vendor/include"),
            "-I",
            str(ROOT / "devicetree/vendor/sun60iw2p1"),
            "-I",
            str(ROOT / "Platform/Common/DeviceTree"),
            "-I",
            str(ROOT / "Silicon/Allwinner/Sun60i/A733/DeviceTree"),
            "-I",
            str(ROOT / "Silicon/Common/Include"),
            str(dts),
        ],
        capture_output=True,
        check=True,
    )
    subprocess.run(
        ["dtc", "-@", "-I", "dts", "-O", "dtb", "-o", str(out_dtb), "-"],
        input=cpp.stdout,
        capture_output=True,
        check=True,
    )


def _compile_overlay_dtbo(dtso: pathlib.Path, out_dtbo: pathlib.Path):
    cpp = subprocess.run(
        [
            "cpp",
            "-nostdinc",
            "-undef",
            "-x",
            "assembler-with-cpp",
            "-I",
            str(ROOT / "devicetree/vendor/include"),
            "-I",
            str(ROOT / "Silicon/Common/Include"),
            str(dtso),
        ],
        capture_output=True,
        check=True,
    )
    subprocess.run(
        [
            "dtc",
            "-@",
            "-I",
            "dts",
            "-O",
            "dtb",
            "-Wno-unit_address_vs_reg",
            "-Wno-reg_format",
            "-Wno-avoid_default_addr_size",
            "-Wno-graph_port",
            "-Wno-graph_endpoint",
            "-o",
            str(out_dtbo),
            "-",
        ],
        input=cpp.stdout,
        capture_output=True,
        check=True,
    )


class OverlayTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._tmpdir = tempfile.TemporaryDirectory(prefix="edk2-overlay-test-")
        cls.tmp = pathlib.Path(cls._tmpdir.name)
        cls.board_dtbs = {}
        cls.board_compats = {}
        cls.overlay_dtbos = {}
        if HAS_DT_TOOLS:
            for bname, dts in BOARDS.items():
                dtb = cls.tmp / f"{bname}.dtb"
                _compile_board_dtb(dts, dtb)
                cls.board_dtbs[bname] = dtb
                cls.board_compats[bname] = _fdtget_strs(dtb, "/", "compatible")
            for dtso in sorted(OVERLAY_DIR.glob("*.dtso")):
                dtbo = cls.tmp / f"{dtso.stem}.dtbo"
                _compile_overlay_dtbo(dtso, dtbo)
                cls.overlay_dtbos[dtso.stem] = dtbo

    @classmethod
    def tearDownClass(cls):
        cls._tmpdir.cleanup()

    def test_fdf_matches_dtso_files(self):
        fdf_text = OVERLAY_FDF.read_text(encoding="utf-8")
        fdf_entries = sorted(
            re.findall(r"Overlays/([A-Za-z0-9._-]+)\.dtbo", fdf_text)
        )
        dtso_stems = sorted(p.stem for p in OVERLAY_DIR.glob("*.dtso"))
        self.assertEqual(
            fdf_entries,
            dtso_stems,
            "RadxaOverlays.fdf.inc must list every .dtso in Platform/Radxa/Overlays",
        )
        self.assertEqual(len(fdf_entries), len(set(fdf_entries)), "Duplicate FDF entries")

    @unittest.skipUnless(HAS_DT_TOOLS, "cpp/dtc/fdtoverlay/fdtget not installed")
    def test_all_overlays_probe_schema_and_symbols(self):
        for stem, dtbo in self.overlay_dtbos.items():
            p_compat = _fdtget_strs(dtbo, "/edk2-probe", "compatible")
            m_compat = _fdtget_strs(dtbo, "/metadata", "compatible")
            self.assertTrue(p_compat, f"{stem}: missing /edk2-probe compatible")
            self.assertEqual(p_compat, m_compat, f"{stem}: compatible mismatch")

            slot = _fdtget_strs(dtbo, "/edk2-probe", "slot")
            self.assertTrue(slot and len(slot) == 1, f"{stem}: missing slot")
            excl = _fdtget_strs(dtbo, "/metadata", "exclusive")
            self.assertTrue(excl, f"{stem}: missing /metadata/exclusive")

            addrs = _fdtget_u32s(dtbo, "/edk2-probe", "i2c-addrs")
            self.assertTrue(addrs, f"{stem}: missing i2c-addrs")
            for addr in addrs:
                self.assertTrue(0x03 <= addr <= 0x77, f"{stem}: bad addr 0x{addr:02x}")

            reg_bytes = (_fdtget_u32s(dtbo, "/edk2-probe", "i2c-reg-bytes") or [1])[0]
            read_bytes = (_fdtget_u32s(dtbo, "/edk2-probe", "i2c-read-bytes") or [1])[0]
            self.assertIn(reg_bytes, (0, 1, 2), f"{stem}: invalid i2c-reg-bytes")
            self.assertTrue(1 <= read_bytes <= 32, f"{stem}: invalid i2c-read-bytes")

            match_raw = _fdtget_raw(dtbo, "/edk2-probe", "i2c-match")
            mask_raw = _fdtget_raw(dtbo, "/edk2-probe", "i2c-mask")
            if match_raw is not None:
                self.assertEqual(
                    len(match_raw) % read_bytes,
                    0,
                    f"{stem}: i2c-match length not multiple of i2c-read-bytes",
                )
            if mask_raw is not None:
                self.assertEqual(
                    len(mask_raw),
                    read_bytes,
                    f"{stem}: i2c-mask length must equal i2c-read-bytes",
                )

            for gprop in ("gpio-pre-clock", "gpio-seq", "gpio-cleanup"):
                gvals = _fdtget_u32s(dtbo, "/edk2-probe", gprop)
                if gvals is not None:
                    self.assertEqual(len(gvals) % 4, 0, f"{stem}: {gprop} misaligned")
                    for i in range(0, len(gvals), 4):
                        _, pin, mode, _ = gvals[i : i + 4]
                        self.assertLess(pin, 32, f"{stem}: {gprop} invalid pin {pin}")
                        self.assertLessEqual(mode, 4, f"{stem}: {gprop} invalid mode {mode}")

            supplies = _fdtget_strs(dtbo, "/edk2-probe", "supplies") or []
            i2c_bus = (_fdtget_strs(dtbo, "/edk2-probe", "i2c-bus") or [None])[0]
            i2c_sup = (_fdtget_strs(dtbo, "/edk2-probe", "i2c-supply") or [None])[0]
            pio_sym = (_fdtget_strs(dtbo, "/edk2-probe", "pio-symbol") or ["pio"])[0]
            clk_owner = (_fdtget_strs(dtbo, "/edk2-probe", "clock-owner") or [None])[0]
            clk_name = (_fdtget_strs(dtbo, "/edk2-probe", "clock-name") or [None])[0]
            clk_pdef = (_fdtget_strs(dtbo, "/edk2-probe", "clock-pinctrl-state") or [None])[0]
            clk_pslp = (_fdtget_strs(dtbo, "/edk2-probe", "clock-pinctrl-sleep") or [None])[0]

            matched_any_board = False
            for bname, bcomp in self.board_compats.items():
                if not any(c in bcomp for c in p_compat):
                    continue
                matched_any_board = True
                bdtb = self.board_dtbs[bname]

                for sym in supplies + [i2c_bus, i2c_sup, pio_sym, clk_owner]:
                    if not sym:
                        continue
                    path = _fdtget_strs(bdtb, "/__symbols__", sym)
                    self.assertTrue(path, f"{stem} on {bname}: missing symbol '{sym}'")
                    if sym in supplies or sym in (i2c_sup, pio_sym):
                        ph = _fdtget_u32s(bdtb, path[0], "phandle")
                        self.assertTrue(ph, f"{stem} on {bname}: '{sym}' missing phandle")

                if clk_owner:
                    cpath = _fdtget_strs(bdtb, "/__symbols__", clk_owner)[0]
                    cnames = _fdtget_strs(bdtb, cpath, "clock-names") or []
                    pnames = _fdtget_strs(bdtb, cpath, "pinctrl-names") or []
                    if clk_name:
                        self.assertIn(clk_name, cnames, f"{stem} on {bname}: clock-name")
                    if clk_pdef:
                        self.assertIn(clk_pdef, pnames, f"{stem} on {bname}: clock-pinctrl")
                    if clk_pslp:
                        self.assertIn(clk_pslp, pnames, f"{stem} on {bname}: clock-pinctrl-sleep")

                # Verify single-overlay application succeeds via fdtoverlay.
                out_dtb = self.tmp / f"apply-{bname}-{stem}.dtb"
                res = subprocess.run(
                    ["fdtoverlay", "-i", str(bdtb), "-o", str(out_dtb), str(dtbo)],
                    capture_output=True,
                    text=True,
                )
                self.assertEqual(
                    res.returncode,
                    0,
                    f"fdtoverlay failed for {stem} on {bname}: {res.stderr}",
                )
                self.assertLess(
                    out_dtb.stat().st_size,
                    bdtb.stat().st_size + FDT_PADDING_BYTES,
                    f"{stem} on {bname} exceeds 256 KiB HOB FDT padding",
                )

            self.assertTrue(matched_any_board, f"{stem}: matched no board DTB")

    @unittest.skipUnless(HAS_DT_TOOLS, "cpp/dtc/fdtoverlay/fdtget not installed")
    def test_multi_overlay_composition_and_conflicts(self):
        combos = [
            (
                "radxa-cubie-a7a",
                ["cubie-a7a-radxa-camera-13m-214", "cubie-a7a-radxa-display-8hd"],
            ),
            (
                "radxa-cubie-a7z",
                ["cubie-a7z-radxa-camera-4k-415-cam2", "cubie-a7z-radxa-display-10fhd"],
            ),
            (
                "radxa-cm-a7",
                [
                    "cm-a73-rpi-cm5-io-radxa-camera-13m-214",
                    "cm-a73-rpi-cm5-io-raspberry-pi-7-inch-touchscreen-2",
                ],
            ),
        ]
        for bname, stems in combos:
            bdtb = self.board_dtbs[bname]
            out_dtb = self.tmp / f"combo-{bname}.dtb"
            res = subprocess.run(
                ["fdtoverlay", "-i", str(bdtb), "-o", str(out_dtb)]
                + [str(self.overlay_dtbos[s]) for s in stems],
                capture_output=True,
                text=True,
            )
            self.assertEqual(res.returncode, 0, f"combo failed on {bname}: {res.stderr}")
            self.assertLess(
                out_dtb.stat().st_size,
                bdtb.stat().st_size + FDT_PADDING_BYTES,
            )

        # Cubie A7Z CAM1 and CAM2 both modify sensor0/vinc00 and MUST share an
        # exclusive resource token ("vind0") so FdtOverlayDxe never applies both.
        cam1_ex = set(_fdtget_strs(self.overlay_dtbos["cubie-a7a-radxa-camera-13m-214"], "/metadata", "exclusive"))
        cam2_ex = set(_fdtget_strs(self.overlay_dtbos["cubie-a7z-radxa-camera-13m-214-cam2"], "/metadata", "exclusive"))
        self.assertIn("vind0", cam1_ex & cam2_ex)

        # RPi Display 2 overlays must specify split read delay and 7-inch ID match.
        for stem in (
            "cubie-a7a-raspi-7inch-touchscreen-2",
            "cubie-a7z-raspi-7inch-touchscreen-2",
            "cm-a73-rpi-cm5-io-raspberry-pi-7-inch-touchscreen-2",
        ):
            dtbo = self.overlay_dtbos[stem]
            delay = _fdtget_u32s(dtbo, "/edk2-probe", "i2c-read-delay-ms")
            self.assertTrue(delay and delay[0] >= 5, f"{stem}: missing i2c-read-delay-ms")
            self.assertEqual(_fdtget_raw(dtbo, "/edk2-probe", "i2c-mask"), b"\x0f")
            self.assertEqual(_fdtget_raw(dtbo, "/edk2-probe", "i2c-match"), b"\x01\x04")

    @unittest.skipUnless(
        HAS_DT_TOOLS and HAS_HOST_C_LIBFDT,
        "gcc/libfdt-dev/dtc required for C host test",
    )
    def test_c_overlay_lib_and_logic_asan(self):
        shim_dir = self.tmp / "shims"
        for rel, content in UEFI_SHIMS.items():
            p = shim_dir / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(content, encoding="utf-8")

        bad_dtso = self.tmp / "bad-symbol.dtso"
        bad_dtso.write_text(
            '/dts-v1/;\n/plugin/;\n&nonexistent_symbol_xyz { status = "okay"; };\n',
            encoding="utf-8",
        )
        bad_dtbo = self.tmp / "bad-symbol.dtbo"
        subprocess.run(
            ["dtc", "-@", "-I", "dts", "-O", "dtb", "-o", str(bad_dtbo), str(bad_dtso)],
            capture_output=True,
            check=True,
        )

        exe = self.tmp / "overlay_host_test"
        subprocess.run(
            [
                "gcc",
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-O1",
                "-g",
                "-fsanitize=address,undefined",
                "-DFDT_OVERLAY_HOST_TEST=1",
                "-I",
                str(shim_dir),
                "-I",
                str(ROOT / "Silicon/Common/Include"),
                "-I",
                str(ROOT / "Silicon/Common/Drivers/FdtOverlayDxe"),
                str(ROOT / "tools/tests/overlay_host_test.c"),
                str(ROOT / "Silicon/Common/Library/FdtOverlayLib/FdtOverlayLib.c"),
                str(ROOT / "Silicon/Common/Drivers/FdtOverlayDxe/FdtOverlayLogic.c"),
                "-lfdt",
                "-o",
                str(exe),
            ],
            check=True,
        )

        res = subprocess.run(
            [
                str(exe),
                str(self.board_dtbs["radxa-cubie-a7a"]),
                str(self.overlay_dtbos["cubie-a7a-radxa-camera-13m-214"]),
                str(self.overlay_dtbos["cubie-a7a-radxa-display-8hd"]),
                str(bad_dtbo),
            ],
            capture_output=True,
            text=True,
        )
        self.assertEqual(res.returncode, 0, f"ASan C test failed:\n{res.stdout}\n{res.stderr}")
        self.assertIn("all assertions passed", res.stdout)


if __name__ == "__main__":
    unittest.main()
