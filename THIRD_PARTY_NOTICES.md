# Third-party notices

The fpvDROID application and project source code are licensed under GNU GPL version 2 only
(`GPL-2.0-only`; see [LICENSE](LICENSE)). The entries below identify incorporated projects,
submodules and assets. Each component retains its stated license; this file does not relicense
independent third-party components. Exact pins and source-path provenance are tracked in
[docs/upstream-provenance.md](docs/upstream-provenance.md).

## GPL-2.0 source and adaptations

- **kepyur** — the application baseline and inherited native DSP/radio code, including the HDZero
  decoder. The fork-base commit `eb0169fdcf73aea1a1363a5a7cc9d9e962942c8c` in
  [gilankpam/kepyur](https://github.com/gilankpam/kepyur) already had the README declaration
  `License: GPL-2.0`. The upstream maintainer later added the full GPLv2 license text in commit
  `2cef29216dfdeafba510336e1cdebe052e5902cc`. The root `LICENSE` in this fork is that GPLv2
  text; the README declares `GPL-2.0-only`.
- **Auburn/fpvDROID upstream synchronization** — eight upstream commits on
  `Auburn/fpvDROID` `main`, from base `5c881b44bdfdddbe3c94f30bffd0a396674791ba` through
  tip `7e8530294adb0c41509a32423248addaa61a8511`. The synchronization imports HDZero symbol/DC
  recovery and picture-start changes, antenna-offset correction, analog DSP optimizations, USB
  framing recovery and thread placement. Some files are direct upstream matches; others are
  fork-specific three-way adaptations. The exact eight commits, merge-base/tree method and
  adapted-file distinctions are recorded in [docs/upstream-provenance.md](docs/upstream-provenance.md).
  The upstream README and `THIRD_PARTY_NOTICES.md` declare fpvDROID GPL-2.0 and wifi-sdr
  GPL-2.0-only. The fork's contribution PR #97 was closed without merge; it is not upstream
  acceptance.
- **Play RX** — GPL-2.0 code adapted into the decoder, radio and stream patches. The importing
  commits are `da6c4f34bc2bffa8dfee1501ce58ba74814b9f22` (picture processing) and
  `79d7afa56891b7297b2fef47342b3778f1c60a75` (diversity, tuning and stream changes). Relevant
  upstream snapshots include [commit
  `82eda4135b8317de9e7e79cd3eaf7e42749c6938`](https://github.com/scerstt/PlayRX/commit/82eda4135b8317de9e7e79cd3eaf7e42749c6938)
  (decoder patches and `tools/gen_testsignal.cpp`) and [commit
  `8e7a3c02c07c98e503843f12e517a6e59a6df56c`](https://github.com/scerstt/PlayRX/commit/8e7a3c02c07c98e503843f12e517a6e59a6df56c)
  (wifi-sdr patch and radio/adapters state). The import history does not pin every adapted hunk to
  one upstream SHA; see the provenance register for that qualification.
- **FPVDesktopWiFiReceiver** — `native/dsp/digital.cpp` / `digital.h` are adapted from
  `src/kp_ext/digital_scan.cpp`; `native/tests/digital_tests.cpp` and
  `native/tools/digital_tx.h` adapt `test/digital_scan_test.cpp`. The importing commit is
  `658301e60622472e9eba9019b43535d384aaa121`. The upstream repository (renamed to
  [Pwn3dP4nd4/FPV-PitScope](https://github.com/Pwn3dP4nd4/FPV-PitScope))
  has a GPLv2 `LICENSE`; the source/test snapshot is
  [commit `70c14afc5994e9f8565a760ec6ef94fcdd706162`](https://github.com/Pwn3dP4nd4/FPV-PitScope/commit/70c14afc5994e9f8565a760ec6ef94fcdd706162).
  Preserve this attribution when modifying the detector or its fixtures.
- **wifi-sdr** — submodule `third_party/wifi-sdr`, pinned at
  `6b70d2275b29afbd179b0bceaecba2c1c16db2b4` from the `gilankpam/wifi-sdr` fork's
  `kepyur-base` branch. Its pinned README explicitly licenses `src/` and `tools/` under
  GPL-2.0-only. Its nested `external/devourer` submodule is pinned at
  `80f0284f5916e0945c3d0e4dbea77c25d699ab0f`.
- **devourer** — the nested submodule above, from
  [snokvist/devourer](https://github.com/snokvist/devourer), a fork of OpenIPC/devourer. The
  actual nested gitlink is `80f0284f5916e0945c3d0e4dbea77c25d699ab0f`. The exact commit resolves
  in both `snokvist/devourer` and `OpenIPC/devourer`; its tree is
  `86c935f1f4c2a6d6e922bfddb621059e89342722` and its root `LICENSE` is GNU GPL version 2.
  (The previously recorded `f46c28a7...` is an OpenIPC upstream commit, not the gitlink used
  by the current wifi-sdr pin.)

## Other third-party components

**Reproducibility and license-closure update (2026-12-11):** the exact gitlink resolves at the immutable commit above. The compiler-resolved include closure was completed and recorded below; see the dated CI evidence and provenance report.

- **Realtek Kestrel HAL files in nested devourer** — the pinned nested submodule
  `snokvist/devourer` at `80f0284f5916e0945c3d0e4dbea77c25d699ab0f` builds the common
  HALBB/HALRF source globs and the RTL8852B/RTL8852C backend source globs by default.
  The following CMake-selected files carry an explicit `SPDX-License-Identifier: BSD-3-Clause`
  notice (Realtek Semiconductor Corp., 2021):
  - `hal/halbb/g6/vendor/halbb_dig.c`
  - `hal/halbb/g6/vendor/halbb_math_lib.c`
  - `hal/halbb/g6/vendor/halbb_8852b/halbb_8852b_api.c`

  The complete 201-header vendor population was also inspected at the exact pin:
  198 headers carry Realtek GPLv2 boilerplate; these three headers carry the same
  BSD-3-Clause notice and are unconditional includes from `halbb_precomp.h`:
  - `hal/halbb/g6/vendor/halbb_ic_hw_info.h`
  - `hal/halbb/g6/vendor/halbb_spatial_reuse.h`
  - `hal/halbb/g6/vendor/halbb_spatial_reuse_ex.h`

  **Compiler-resolved closure (2026-12-10):** CI compiled both Kestrel object targets with
  8852B and 8852C enabled and captured GCC `-H` traces. The compiler-resolved union contains
  191 repository-local included files: 184 vendor headers (181 GPLv2, three BSD-3-Clause)
  and seven local shim/glue headers (two with explicit Realtek GPLv2 boilerplate; five under
  devourer's root GPLv2 license). HALBB reaches 125 files (120 vendor HALBB + five local);
  HALRF reaches 75 files (64 vendor HALRF + five shared HALBB vendor + six local). All three
  BSD-3-Clause headers listed above are in the actual compiler-resolved closure. The build
  compiled 55 C translation units: 51 vendor C sources (48 GPLv2, three BSD-3-Clause) and
  four local glue/helper C sources under devourer's root GPLv2 license. Raw-data tables are
  contained in vendor `.h` files and are included in that trace. The complete 201-header
  vendor population remains classified independently (198 GPLv2, three BSD-3-Clause).

  Preserve this BSD-3-Clause notice for these files in source and binary redistributions:

  ```
  BSD 3-Clause License

  Copyright (c) 2021, Realtek Semiconductor Corp. All rights reserved.

  Redistribution and use in source and binary forms, with or without modification,
  are permitted provided that the following conditions are met:

  1. Redistributions of source code must retain the above copyright notice, this
     list of conditions and the following disclaimer.
  2. Redistributions in binary form must reproduce the above copyright notice,
     this list of conditions and the following disclaimer in the documentation
     and/or other materials provided with the distribution.
  3. Neither the name of the Realtek nor the names of its contributors may
     be used to endorse or promote products derived from this software without
     specific prior written permission.

  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
  ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
  WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
  DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR
  ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
  (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS
  OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
  THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
  NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN
  IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
  ```

- **libusb** — submodule `third_party/libusb`, pinned at
  `15a7ebb4d426c5ce196684347d2b7cafad862626` (version 1.0.29), under GNU LGPL version 2.1.
  The upstream `COPYING` file is retained in the submodule. The Android build compiles libusb as a separate `libusb-1.0.so` shared library and packages it beside
  `libfpvdroid.so`; the app library records a dynamic dependency on it. CI checks the matching
  shared object for every packaged app ABI. The Android workflow also builds a modified,
  interface-compatible `libusb-1.0.so` from the pinned source, substitutes it into the x86_64 APK,
  installs the APK on an API 35 x86_64 Android emulator, and passes
  `LibusbRuntimeSubstitutionTest.modifiedSharedLibraryLoadsAndInitializes` (workflow run
  [49138957137](https://github.com/Piroman1200/Analog-SDR-FPV/actions/runs/49138957137),
  2026-12-13). This verifies the tested emulator/package configuration only; it is not a claim
  about every physical Android device or Android version. A fork-built release APK and
  physical-device compatibility remain separate release-readiness checks. Debug distribution artifacts include this
  notice register and the full LGPL-2.1 text. The supported modification path remains to change the
  pinned libusb source, rebuild the APK, and re-sign it; see `docs/development.md`.
- **HDZero OSD font** — `android/app/src/main/assets/osd/BTFL_000.bmp`, the Betaflight OSD font
  from [hdzero-goggle](https://github.com/hd-zero/hdzero-goggle)
  (`mkapp/app/resource/OSD/FC/BTFL_000.bmp`), unmodified. Its blob matches the upstream file;
  the following MIT notice is retained.

```
MIT License

Copyright (c) 2022 The HDZero Goggle Project

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## coi-serviceworker

`web/site/coi-serviceworker.js` is from [coi-serviceworker](https://github.com/gzuidhof/coi-serviceworker),
version 0.1.7, upstream commit
`6229991f4651cdfc5ec755599680547a9c3bd9f2`, and is distributed under the MIT License. Its
license text is retained at `web/site/coi-serviceworker.LICENSE`.

```
MIT License

Copyright (c) 2021 Guido Zuidhof

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```
