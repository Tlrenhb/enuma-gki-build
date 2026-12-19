#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
GITHUB_WORKSPACE=${GITHUB_WORKSPACE:-$(pwd)}
test "$(git -C kernel rev-parse HEAD)" = ae01bac6d1d443381b039cd00c15a94501dd6c94
git -C kernel apply --check "$GITHUB_WORKSPACE/gki/enuma.patch"
git -C kernel apply "$GITHUB_WORKSPACE/gki/enuma.patch"
test -f overlay/arch/arm64/boot/dts/qcom/sm8250-xiaomi-enuma.dts
test -f overlay/arch/arm64/configs/enuma_gki.fragment
test -f overlay/drivers/input/touchscreen/novatek_nt36523/nt36523.c
cp overlay/arch/arm64/boot/dts/qcom/sm8250-xiaomi-enuma.dts kernel/arch/arm64/boot/dts/qcom/
cp overlay/arch/arm64/boot/dts/qcom/sm8250-xiaomi-elish-common.dtsi kernel/arch/arm64/boot/dts/qcom/
cp overlay/arch/arm64/boot/dts/qcom/pm8150b.dtsi kernel/arch/arm64/boot/dts/qcom/
cp overlay/arch/arm64/configs/enuma_gki.fragment kernel/arch/arm64/configs/
mkdir -p kernel/drivers/input/touchscreen/novatek_nt36523
cp overlay/drivers/input/touchscreen/novatek_nt36523/* kernel/drivers/input/touchscreen/novatek_nt36523/
mkdir -p kernel/drivers/input/misc
cp overlay/drivers/input/misc/xiaomi_keyboard.c kernel/drivers/input/misc/
cp overlay/drivers/input/misc/Kconfig kernel/drivers/input/misc/
cp overlay/drivers/input/misc/Makefile kernel/drivers/input/misc/
mkdir -p kernel/drivers/input/fingerprint/goodix
cp overlay/drivers/input/fingerprint/goodix/* kernel/drivers/input/fingerprint/goodix/
cp overlay/drivers/input/fingerprint/Kconfig kernel/drivers/input/fingerprint/
cp overlay/drivers/input/fingerprint/Makefile kernel/drivers/input/fingerprint/
cp overlay/drivers/input/Kconfig kernel/drivers/input/
cp overlay/drivers/input/Makefile kernel/drivers/input/
mkdir -p kernel/drivers/power/supply
cp overlay/drivers/power/supply/Kconfig kernel/drivers/power/supply/
cp overlay/drivers/power/supply/Makefile kernel/drivers/power/supply/
cp overlay/drivers/power/supply/bq27xxx_battery_i2c.c kernel/drivers/power/supply/
cp overlay/drivers/power/supply/bq27xxx_battery.c kernel/drivers/power/supply/
cp overlay/drivers/power/supply/xiaomi_dual_bq27z561.c kernel/drivers/power/supply/
cp overlay/drivers/power/supply/bq2597x_monitor.c kernel/drivers/power/supply/
cp overlay/drivers/power/supply/smb5_monitor.c kernel/drivers/power/supply/
for f in \
  arch/arm64/kernel/enuma_fdt_display.c \
  drivers/dma-buf/heaps/enuma_ion.c \
  drivers/clk/qcom/gcc-sm8250.c \
  drivers/clk/qcom/clk-rpmh.c \
  drivers/irqchip/qcom-pdc.c \
  drivers/pinctrl/qcom/pinctrl-sm8250.c \
  drivers/phy/qualcomm/phy-qcom-qmp-ufs.c \
  drivers/ufs/host/ufshcd-pltfrm.c \
  drivers/watchdog/qcom-wdt.c \
  drivers/regulator/rpmh-regulator.c \
  drivers/regulator/Kconfig \
  drivers/regulator/Makefile \
  drivers/video/backlight/ktz8866.c \
  drivers/video/backlight/ktz8866-enuma.h \
  include/dt-bindings/regulator/qcom,rpmh-regulator-levels.h ; do
  if [ -f "overlay/$f" ]; then
    mkdir -p "kernel/$(dirname "$f")"
    cp "overlay/$f" "kernel/$f"
  fi
done
cp overlay/Documentation/devicetree/bindings/power/supply/bq27xxx.yaml kernel/Documentation/devicetree/bindings/power/supply/
python3 - <<'PY_PATCH'
import re
from pathlib import Path
p = Path('kernel/arch/arm64/kernel/head.S')
t = p.read_text()
pat = r'\.quad\s+0\s+(?:// Image load offset from start of RAM, little-endian)'
new, n = re.subn(pat, '.quad 0x00080000 // Image load offset (enuma: ABL expects 0x80000 like stock kona)', t, count=1)
if n != 1:
    raise SystemExit('text_offset patch failed: pattern not found')
p.write_text(new)
print('patched text_offset -> 0x80000')
PY_PATCH

python3 - <<'PY'
from pathlib import Path
kconfig = Path('kernel/drivers/input/touchscreen/Kconfig')
text = kconfig.read_text()
marker = 'config TOUCHSCREEN_NOVATEK_NVT_TS\n'
block = ('config TOUCHSCREEN_NOVATEK_NT36523_SPI\n'
         '\ttristate "Novatek NT36523 SPI touchscreen"\n'
         '\tdepends on SPI && INPUT_TOUCHSCREEN\n'
         '\tdepends on FW_LOADER\n'
         '\thelp\n'
         '\t  Say Y or M here to enable the Novatek NT36523 SPI touchscreen\n'
         '\t  controller used by Xiaomi Pad 5 Pro 5G (enuma).\n\n')
if 'config TOUCHSCREEN_NOVATEK_NT36523_SPI' not in text:
    if marker not in text:
        raise SystemExit('touchscreen Kconfig marker missing')
    kconfig.write_text(text.replace(marker, block + marker, 1))
makefile = Path('kernel/drivers/input/touchscreen/Makefile')
text = makefile.read_text()
line = 'obj-$(CONFIG_TOUCHSCREEN_NOVATEK_NT36523_SPI) += novatek_nt36523/\n'
if line not in text:
    lines = text.splitlines(True)
    for index, current in enumerate(lines):
        if 'obj-$(CONFIG_TOUCHSCREEN_NOVATEK_NVT_TS)' in current:
            lines.insert(index + 1, line)
            makefile.write_text(''.join(lines))
            break
    else:
        raise SystemExit('touchscreen Makefile marker missing')
dts_makefile = Path('kernel/arch/arm64/boot/dts/qcom/Makefile')
text = dts_makefile.read_text()
line = 'dtb-$(CONFIG_ARCH_QCOM) += sm8250-xiaomi-enuma.dtb\n'
if line not in text:
    dts_makefile.write_text(text + line)
PY
git -C kernel diff --check
git -C kernel diff --stat
