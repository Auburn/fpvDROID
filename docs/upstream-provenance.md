# Upstream provenance and licensing register

This register records the source lineage, immutable revisions and redistributed components verified for the current `main` tree. It distinguishes imported source from dependencies and assets. A repository relationship or README credit alone is not treated as proof of the provenance of every file.

## Project baseline and license

### Auburn/fpvDROID
- Repository: https://github.com/Auburn/fpvDROID
- Fork: https://github.com/Piroman1200/Analog-SDR-FPV
- Fork point: `565a8b6ad10153a449c812ff7667cf59475958c5` (2026-12-09).
- Role: inherited Android application, native radio/DSP code and project history.
- Additional upstream import: `5c881b44bdfdddbe3c94f30bffd0a396674791ba` (2026-12-11), applied as a follow-up to the conflict-resolved integration. This snapshot adds HDZero missing-sample recovery: the equalizer detects unreadable symbol runs and asks the sync side to validate symbol timing against the cyclic prefix, with synthetic and watch-thread regression coverage. Adapted from [Auburn/fpvDROID](https://github.com/Auburn/fpvDROID); upstream commit SHA is retained in the integration commit message.
- Additional upstream import: `9eb00f84ba5c9800a8462f60b47808493699f4c2` (2026-12-11), imported in the conflict-resolved integration branch. This snapshot supplies HDZero symbol-kind/stream-slip improvements, mode detection updates, expanded synthetic decoder tests, case-parallel CTest support, desktop test-runner changes and adaptive launcher assets. Fork-specific README/development documentation, app versioning, fold DSP and renderer work were retained or reconciled separately. The import is an adaptation of the upstream repository history, not a claim that every resulting file is byte-identical.
- **2026-12-12 upstream synchronization:** the integration tree imports the next eight commits from `Auburn/fpvDROID` after base `5c881b44bdfdddbe3c94f30bffd0a396674791ba`, through upstream tip `7e8530294adb0c41509a32423248addaa61a8511`. The exact source commits are:
  - `9fed9fc96d97e3d178290fc5c0188e6c3f7b633c` — HDZero symbol-window recovery after missing samples.
  - `cb757c2931c715d1a66932fe8d9775749765669d` — HDZero pilot/DC correction using neighbouring samples.
  - `d3dee77a731dda40ebef62096f54e7550d4e45dd` — single-antenna adapter-offset correction.
  - `2a52c61fef6a8274c715c0a459ec773b5dd05a22` — HDZero block-value calibration against goggles DVR output.
  - `4765a414798a3e59d801351a0940664e61c54505` — analog DSP path optimizations with output-preservation tests.
  - `1b946541fec8a4d11bd4ce7fe092380c3387fe3f` — USB stream framing recovery, adapter reopen and thread placement.
  - `bc93680490e3519e57b65445544c9374f3868465` — HDZero picture-start learning from clean frames.
  - `7e8530294adb0c41509a32423248addaa61a8511` — HDZero front-end thread placement when the fastest core is clock-capped.
- The synchronization report is `agents/chatgpt-orchestrator/results/023-upstream-20261212.md`. It records merge base `5c881...`, fork base tree `4d84bddc7059f71e52821c1af6c82c5fef4b8b98`, upstream tip `7e853...`, 66 upstream-delta paths (56 taken directly where the fork still matched the merge base; 10 three-way reconciled with fork changes), and no required fork-file deletions. The resulting tree merge does **not** claim that upstream commit ancestry was preserved. Files whose local blob differs from the upstream tip are adaptations/reconciliations, not verbatim copies; for example `gain_control.cpp/.h`, `blocks.cpp` and `frontend.cpp` differ, while `hdz_gain.h` and `radio_hdz.cpp` match the cited upstream tip.
- The fork's contribution PR #97 to `Auburn/fpvDROID` was closed without merge. That PR is not evidence that upstream accepted the fork's changes. The upstream source for this synchronization is the eight immutable commits listed above, not the fork's PR #97 diff. The upstream README at the cited tip identifies fpvDROID as a fork of kepyur; its `THIRD_PARTY_NOTICES.md` declares fpvDROID GPL-2.0 and wifi-sdr GPL-2.0-only. The fork's GPL-2.0-only project license is compatible with this source lineage.
- The fork's root `LICENSE` is the canonical GNU GPL version 2 text. Its blob is identical to kepyur's `LICENSE` blob (`1f963da0d1ca40ea60730c03befcbbc6771740c3`). The README declares the application/project source as `GPL-2.0-only`; the earlier note in this file claiming that the root license was missing is superseded by PR #22.
- The source lineage is not a blanket license for every separate dependency or asset. Use the component entries below and retain their own notices.

### gilankpam/kepyur
- Repository: https://github.com/gilankpam/kepyur
- Merge-base with the fpvDROID history: `eb0169fdcf73aea1a1363a5a7cc9d9e962942c8c`.
- At that merge-base, the README already declared `GPL-2.0`. The upstream `LICENSE` was added in commit `2cef29216dfdeafba510336e1cdebe052e5902cc`; inspected license blob: `1f963da0d1ca40ea60730c03befcbbc6771740c3`.
- Role: inherited decoder, DSP, radio and Android baseline. The HDZero decoder under `native/dsp/hdz/` is identified by the project README/development notes as kepyur's decoder. Preserve upstream notices when modifying inherited files.

## Imported/adapted source

### Play RX
- Repository: https://github.com/scerstt/PlayRX
- License: repository `LICENSE` is GNU GPL version 2.
- Verified source snapshots relevant to the imports:
  - `82eda4135b8317de9e7e79cd3eaf7e42749c6938` (2026-11-18): contains `patches/kepyur-0001-comb-luma.patch` through `kepyur-0004-smooth-lines.patch`, `patches/devourer-0001-windows-usb.patch`, and `tools/gen_testsignal.cpp`.
  - `8e7a3c02c07c98e503843f12e517a6e59a6df56c` (2026-11-19): contains `patches/wifi-sdr-0001-windows.patch` and the contemporaneous radio/adapters implementation.
- fpvDROID importing commits:
  - `da6c4f34bc2bffa8dfee1501ce58ba74814b9f22`: picture-processing port in `native/dsp/video.cpp` / `video.h`, plus the synthetic signal tool.
  - `79d7afa56891b7297b2fef47342b3778f1c60a75`: diversity, off-centre tuning and stream changes; also introduces the submodule patch workflow.
- `patches/README.md` distinguishes Play RX-derived changes from additional fpvDROID-specific changes. The importing commit messages identify Play RX but do not record one upstream SHA for every adapted hunk. The two source snapshots above anchor the relevant upstream patch/code state; do not claim a line-for-line source mapping where the import history does not prove one.

### FPVDesktopWiFiReceiver
- Original repository attribution: https://github.com/Pwn3dP4nd4/FPVDesktopWiFiReceiver (the repository was subsequently renamed to https://github.com/Pwn3dP4nd4/FPV-PitScope).
- License: root `LICENSE` is GNU GPL version 2.
- Source revision: `70c14afc5994e9f8565a760ec6ef94fcdd706162` (2026-11-22), which contains `src/kp_ext/digital_scan.cpp` and `test/digital_scan_test.cpp`.
- fpvDROID importing commit: `658301e60622472e9eba9019b43535d384aaa121`. It identifies the source paths and the upstream detector/test PRs. The ported paths are `native/dsp/digital.cpp` / `digital.h`, `native/tests/digital_tests.cpp` and `native/tools/digital_tx.h`.
- The detector and test/fixture adaptations remain GPL-derived; retain this attribution.

## Pinned submodules

| Component | Repository / configured URL | Exact pin in this tree | License evidence and notes |
|---|---|---|---|
| wifi-sdr | `gilankpam/wifi-sdr` (fork of `snokvist/wifi-sdr`) | `third_party/wifi-sdr`: `6b70d2275b29afbd179b0bceaecba2c1c16db2b4`; `.gitmodules` tracks branch `kepyur-base` | Pinned README says `src/` and `tools/` are GPL-2.0-only. The README says vendor firmware/driver files are extracted locally and are not committed. |
| devourer | `snokvist/devourer` (fork of `OpenIPC/devourer`), nested at `third_party/wifi-sdr/external/devourer` | `80f0284f5916e0945c3d0e4dbea77c25d699ab0f` (the gitlink in the pinned wifi-sdr tree) | The exact commit resolves in both `snokvist/devourer` and `OpenIPC/devourer` to tree `86c935f1f4c2a6d6e922bfddb621059e89342722`; its root `LICENSE` is GNU GPL version 2. The 51 CMake-selected Kestrel vendor C sources were re-fetched at this pin; three carry explicit BSD-3-Clause notices. All 201 vendor headers were also individually classified: 198 carry GPLv2 boilerplate and three carry BSD-3-Clause notices. The exact recursive header include closure remains to be recorded; see `THIRD_PARTY_NOTICES.md` and the UP-001 report. **Do not use the former `f46c28a7...` value**: that is an OpenIPC/devourer commit, not the nested gitlink currently pinned here. |

| libusb | `https://github.com/libusb/libusb.git` | `third_party/libusb`: `15a7ebb4d426c5ce196684347d2b7cafad862626` | Version 1.0.29; upstream `COPYING` is LGPL-2.1 and remains in the submodule. `native/cmake/libusb_android.cmake` builds it as the separately loadable `libusb-1.0.so` shared library; `native/CMakeLists.txt` links `devourer` against that shared target for Android (radio enabled by default). Android CI verifies that the debug APK packages `libusb-1.0.so` separately and that `libfpvdroid.so` has a `DT_NEEDED` dependency on it. The development guide documents modifying the interface-compatible libusb source and rebuilding/re-signing the app. This is the intended LGPL-2.1 §6(b) shared-library mechanism; verify CI and a real fork-built release APK before treating the distribution gate as complete. |

**Reproducibility correction (2026-12-10):** the earlier failed commit lookup used a malformed SHA (one missing `d` in `...d0e4dbea...`). The exact pinned object resolves in the advertised repository and in the OpenIPC fork; the root GPLv2 LICENSE and source tree have been re-fetched at the immutable pin.

**Compiler-resolved Kestrel include closure (2026-12-10):** CI successfully compiled both `kestrel_halbb` and `kestrel_halrf` object targets at the exact pinned devourer gitlink, with both 8852B and 8852C options enabled and GCC `-H` include tracing. The build compiled 55 C translation units: 51 CMake-selected vendor C sources (48 with Realtek GPLv2 boilerplate; three with BSD-3-Clause notices) plus four local glue/helper C files covered by devourer's root GPLv2 license. The compiler-resolved union is 191 repository-local included files: 184 vendor headers and seven local shim/glue headers. The per-target closures are 125 files for HALBB (120 vendor HALBB headers + five local headers) and 75 for HALRF (64 vendor HALRF headers + five shared HALBB vendor headers + six local headers); the union has nine shared entries. Of the 184 reachable vendor headers, 181 carry Realtek GPLv2 boilerplate and three carry BSD-3-Clause notices: `halbb_ic_hw_info.h`, `halbb_spatial_reuse.h`, and `halbb_spatial_reuse_ex.h`. All three BSD headers are compiler-reachable. The seven non-vendor headers are two explicit Realtek GPLv2 shim headers and five local shim/glue headers under devourer's root GPLv2 license. The complete 201-header vendor population was also individually classified (198 GPLv2, three BSD-3-Clause); the compiler trace now establishes the exact reachable subset. Raw-data tables are included in vendor `.h` files and were therefore included in the compiler trace.

The CI artifact records the raw compiler trace, the combined include closure, separate per-target closures, and the compiled translation-unit list. This closes the recursive Kestrel include-closure requirement for the pinned CMake configuration.

The nested devourer pin is read from the git tree of the exact wifi-sdr gitlink above, not from a moving branch or current upstream default branch. The nested repository's `.gitmodules` URL is `https://github.com/snokvist/devourer`.

## Bundled assets

### HDZero OSD font
- Fork path: `android/app/src/main/assets/osd/BTFL_000.bmp`.
- Upstream path: `hd-zero/hdzero-goggle:mkapp/app/resource/OSD/FC/BTFL_000.bmp`.
- The fork blob SHA `1db263fb2966424543ee58f2280b35cc1f76e3f0` matches both the HDZero upstream file and the kepyur copy, confirming that this bitmap is unmodified.
- License: MIT; the full notice is reproduced in `THIRD_PARTY_NOTICES.md`.

### coi-serviceworker
- Fork paths: `web/site/coi-serviceworker.js` and `web/site/coi-serviceworker.LICENSE`.
- Upstream: https://github.com/gzuidhof/coi-serviceworker
- Exact source revision: `6229991f4651cdfc5ec755599680547a9c3bd9f2` (v0.1.7); the JavaScript blob SHA matches the fork's file (`72cc646784292087f7a5226fd49c18ce55d689b0).
- License: MIT; the adjacent license file matches the upstream MIT license text.

## Build/test dependencies and remaining limits

- `android/app/build.gradle.kts` declares JUnit 4.13.2, Robolectric 4.17 and an Android framework test artifact only under test configurations. Android Gradle Plugin and Kotlin are build plugins. No runtime Maven dependency is declared in that file; this does not replace checking the resolved dependency graph for a release build.
- **LGPL upstream release history (2026-12-10):** the fork's `README.md` directs users to `Auburn/fpvDROID` for both the latest release and `main-latest`. Upstream published `v0.1.1` at commit `b31d68b2406f2c9a052073e949aae4739627be82`; the release metadata lists one `fpvdroid.apk` asset (6,992,819 bytes; SHA-256 `2191b85c5ebb4970db8faa43bb4e562ace732a029637afb0d804c655842fe725`). The upstream `main-latest` release also lists only an APK. Those upstream APKs predate the shared-library change in this fork and are not covered by this fork's build verification; the fork README now directs users to this repository's own releases. A new fork release must pass the shared-library APK check before distribution. The upstream APK bytes were not inspected, so no conclusion is made about those historical binaries.
- This is a source/provenance audit, not legal advice or a byte-for-byte audit of every historical blob. Re-audit when submodule gitlinks, patches, bundled assets or build dependencies change.

## Rules for future reuse

For each new third-party component, record its canonical repository, exact immutable commit/release, source paths, license text, modifications and required notices. Preserve copyright headers and upstream license files. Distinguish original work, verbatim reuse, adaptations and research influence. If license or provenance is unclear, stop code reuse and report BLOCKED rather than guessing.
