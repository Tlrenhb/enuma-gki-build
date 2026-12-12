# Source provenance

The repository contains source material needed to reproduce the enuma kernel build. Original copyright notices and per-file license identifiers are retained.

| Directory | Source and local changes |
| --- | --- |
| `gki/enuma.patch` | Patch against Android Common Kernel commit `ae01bac6d1d443381b039cd00c15a94501dd6c94`, Android 15 / Linux 6.6.144. Includes board-gated DT fixups, UFS ICE / QSEE shared-memory interoperability, display power, GPUCC, SMMU and LLCC integration. |
| `overlay/` | enuma device support applied on top of that patch, including device trees, platform clock/regulator bindings, and touch, battery, keyboard and fingerprint driver sources. |
| `display-drivers/` | Qualcomm CodeLinaro display techpack tag `DISPLAY.LA.5.0.r1-08300-pakala.0`, with ACK 6.6 adaptations and Kona 7 nm PLL source backported from Qualcomm/Xiaomi 5.15 display code. See the retained `NOTICE` and source headers. |
| `kgsl-driver/` | Qualcomm CodeLinaro graphics-kernel tag `GRAPHICS.LA.15.0.r1-08000-pakala.0` (upstream commit `f94f4c58c39b2887d0e197fe5e25ffb154a10996`), with ACK compatibility headers and Kona/A650 integration. |
| `gki/apply.sh`, `gki/crc_check.py`, `.github/workflows/` | Build and verification glue for this port. GPL-2.0-only. |

Public upstreams:

- [Android Common Kernel](https://android.googlesource.com/kernel/common/).
- [Qualcomm display-drivers](https://git.codelinaro.org/clo/la/techpack/display-drivers).
- [Qualcomm graphics-kernel](https://git.codelinaro.org/clo/la/platform/vendor/qcom-opensource/graphics-kernel).
- [Xiaomi kernel open source](https://github.com/MiCode/Xiaomi_Kernel_OpenSource).
- [Android STG](https://android.googlesource.com/platform/external/stg/), built from tag `android-14.0.0_r63` by the workflow.

The source checksums in `gki/source-sha256.txt` cover the exact overlay, display and GPU source snapshot and kernel patch used by Actions. Recompute this file whenever those inputs change.

No proprietary firmware images are distributed here. Upstream source declarations referring to firmware filenames do not embed the firmware. Module signing keys are generated inside the build and remain private to that build environment.
