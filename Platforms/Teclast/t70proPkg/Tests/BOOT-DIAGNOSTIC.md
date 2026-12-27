# T70 UEFI setup and console tests

Use **Del** at the logo to open UEFI Setup or **Volume Up** to open the one-time boot menu.
Device Manager contains the LTE radio preference on modem builds and the GPU memory
limit on Windows SD builds. The normal front page and the recovery Shell no longer
print the temporary boot counters. Device Check is available only in its diagnostic build.

BDS still clears the previous RAM record at entry and writes a new signature after
publishing its fields. The virtual tablet uses that record to time input at the logo.
It does not establish that the OS or physical peripherals work.

- `DeviceBootManagerTest` covers Delete registration, modifier combinations, failed
  lookup, ordinary boot order, RAM record freshness and quiet Shell recovery.
- `GpuMemoryTest` exercises the HII choices with synthetic variables and files,
  including media changes, failed writes, unavailable storage and re-entry.
- `Tests/Qemu/test-gpu-memory-menu.py` boots the product image with a USB keyboard
  and then with only the tablet buttons. It compares the displayed parent page
  before entry and after a single Esc in each manager. It checks the restored GPU
  limit and verifies that browsing and cancellation leave the synthetic SD unchanged.

## Larger console text

For T70 builds carrying `T70PRO_RAM_DIAGNOSTICS`, GraphicsConsole now uses
**16×38 pixel cells**, a nearest-neighbor 2× rendering of the existing 8×19
font, when the current GOP mode is at least 1280×950. This enlarges the
existing console and text-based HII menu.
The font is rendered into an offscreen HII bitmap and copied to the existing
GOP Blt interface. No GPU driver, framebuffer mapping, hardware display mode,
power setting, or input callback is changed.

Cell counts, centering, line scroll, line-buffer allocation, and cursor pixels
use the same scale. Outputs smaller than that threshold retain the original
1× font to preserve an 80×25 console. In particular a 1200×2000 portrait mode
does **not** enlarge; the actual active orientation must be checked on device.
Existing stock-panel evidence (`display-lk-handoff.json`,
`stock_panel_and_drm_binary_review.mode`) records 2240×1400. Both that mode
and its 1400×2240 rotation qualify for 2× and are covered by the UI mock.
This is not a new reading of the currently running firmware GOP.
Other builds without the T70 define retain 1× rendering. Allocation, HII, or
GOP failures can omit text; no new retry or blocking wait is added.

`test-console-scale.py` compiles extracted actual mode-generation, scaled
drawing, cursor, OutputString, and SetMode functions with ASan/UBSan mocks. It checks
threshold modes, exact doubled pixels, wide-cell allocation, cursor erase,
real newline scrolling, allocation/HII/GOP failures, and builds with and
without the T70 define. SetMode failure injection verifies that the old buffer/mode survives failed
allocation or GOP transition, and that successful 2×/1× switches replace the
buffer exactly once. Initial failures, cursor read failure, best-effort cursor
restoration, and clear failures are covered. A GOP failure after partial
hardware changes cannot be repaired by this mock or guaranteed by the console.
The full browser, real HII glyphs, firmware build, and tablet visibility
have not been validated by this test. This still requires a separately
prepared firmware image and device verification; existing images do not change.

### Text and cursor boundary regression

The host test also executes the actual scaled/unscaled draw dispatch and
SetCursorPosition. Narrow, wide-marker and mixed strings at columns 77–79,
first/last rows, repeated full-line wrapping, and the largest valid text mode
are exercised. Mock GOP validates dimensions and pitch; ASan checks accesses
to allocated bitmap buffers. HII/GOP draw failures are injected through the
real OutputString path. Real glyph shapes and wide-Unicode font availability
remain untested.

A cursor-erasure failure now returns its error without changing the logical
position. If drawing the cursor at its new location fails after the move, the
new logical location remains set and the error is returned. Neither behavior
claims restoration of pixels after a partially failing GOP operation.

### QueryMode and HII layout contract

The host suite executes actual QueryMode and the selected CustomizedDisplayLib
`ScreenDimensionInfoValidate`, connected through the mocked ConOut. Every
generated valid mode is selected, queried, checked for at least 80×25 cells,
passed through HII dimension validation, and scrolled at its bottom row.
Reserved unsupported modes, out-of-range mode numbers, and requested HII
rectangles exceeding queried bounds are rejected. Footer fixtures with
0/3/6/9 hotkeys fit the tested layouts. This is not a full interactive menu test.

At 2×, stock landscape 2240×1400 has a full-width 140×36 text mode; portrait
1400×2240 has 87×58. Both retain mode 0 at 80×25. Portrait also supports mode 1
at 80×50; landscape does not have enough pixel height for that mode and reports
it unsupported. QueryMode, the selected mode, HII dimensions, and scrolling
remain consistent in these host checks. No new production defect was found.
