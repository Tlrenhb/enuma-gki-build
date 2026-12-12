# novatek_nt36523 —— NT36523 SPI 触摸驱动（4.19 enuma vendor → 6.6 最小移植，第一步）

单文件驱动：`nt36523.c`（约 1350 行），只做「SPI 协议 + 芯片识别 + 固件 host-download +
多点坐标上报 + 电源管理」。产测/调试/UI 定制类功能全部未迁移，见下。

## 协议来源（全部取自 stock 4.19 enuma 驱动）

| 功能 | 来源 |
| --- | --- |
| SPI 读写、page select | `nt36523/nt36xxx.c:319-428`（`spi_read_write`/`CTP_SPI_READ`/`CTP_SPI_WRITE`/`nvt_set_page`） |
| 写指定地址 | `nt36xxx.c:437-462`（`nvt_write_addr`） |
| eng reset / bootloader reset / boot ready | `nt36xxx.c:521-535, 596-602, 643-654` |
| BLD CRC enable / FW CRC enable | `nt36xxx.c:471-512` |
| 固件头解析 / 分块写 SRAM / 下载主流程 | `nt36xxx_fw_update.c:52-79, 142-299, 538-576, 586-629, 689-898, 986-1033` |
| 芯片识别（trim id） | `nt36xxx.c:2018-2079` + `nt36xxx_mem_map.h`（`NT36523_memory_map`、`trim_id_table`、`NT36523_hw_info.hw_crc = 2`） |
| reset 状态机 / fw info / project id | `nt36xxx.c:740-773, 783-871` |
| 坐标上报与 65 字节包校验 | `nt36xxx.c:1681-1718, 1729-1938` |
| suspend / resume | `nt36xxx.c:3579-3764` |
| DTS 属性 | 原厂 4.19 vendor 设备树的 `qcom/enuma-sm8250.dtsi` |

关键硬件事实，驱动里都按此实现：

- 写：首字节 `addr | 0x80`，随后 payload；读：首字节 `addr & 0x7F`，传输比请求多 1 字节，
  控制器有 1 字节流水延迟，payload 从 `rx[2]` 开始（因此 `buf[1..len-1]`）。
- page select：写 `{0xFF, addr >> 15, addr >> 7}`，之后首字节的低 7 bit 作为页内索引。
- 触摸包在 event buffer 页（`0x2FE00`）索引 0，65 字节：`sum(buf[1..64])` 取反加一 == `buf[65]`。
- 该 IC **没有 flash**：每次上电 / 屏 reset 后必须由 host 把固件下载到 SRAM。NT36523 走
  hw_crc == 2 的路径（BLD CRC 寄存器 + 分块 SRAM 写入 + BOOT_RDY + 等待 reset state 0xA0）。
- enuma 实际固件（`novatek_nt36523_k81_fw01.bin`）header 里 `fw[0x20] & 0x02` 为 1，
  即 cascade 镜像：info 区只扫到 `header_end/2`，最后一节从 `header_end - 0x10` 重读，并且下载时
  需要 `TX_AUTO_COPY_EN=0x69` 与 `SPI_DMA_TX_INFO` 轮询。驱动按 vendor 行为完整实现了这一分支。

## 保留的功能

- SPI 读写/重试、page select、eng/bootloader reset
- 芯片识别（trim id `0x3F004`，失败回退 `0x1F64E`；只接受 NT36523 id `23 65 03`）
- 固件 host-download：`request_firmware` + 镜像校验（`NVT`/`MOD` 结束标志、版本字节互补）+ 头解析 +
  3 次重试；下载失败返回错误并使 probe 失败 / resume 返回错误
- fw info 读取（版本、面板分辨率、sensor 行列数、project id），并用固件上报的分辨率设置 input 量程
- 10 点 MT protocol B 上报、包校验、0x77 握手包丢弃、0xFD/0xFE 崩溃标志告警后丢弃
- `dev_pm_ops`：suspend 下发 deep sleep(0x11)、切 `pmx_ts_suspend` pin state、释放触点；
  resume 切回 active pin state 并重新下载固件（屏 reset 会清掉 SRAM），再等 baseline ready
- devm GPIO descriptor（`novatek,reset-gpio` 可选、`novatek,irq-gpio` 或 `spi->irq`）、pinctrl
- `spi_device_id` + `of_match_table`（`novatek,NVT-ts-spi`），`module_spi_driver`

## 未迁移（有意不做）

- `/proc/NVTSPI` flash 读写节点、`/proc/nvt_extra`、MP/自测（`nt36xxx_mp_ctrlram.c`）、
  testdata 接口、`sysfs` 面板属性（cg_color/cg_maker/display_maker）
- lockdown info 读取 + 面板/display-maker 匹配（`novatek,config-array-size`、`novatek,cfg_N`）：
  固件名直接由 DT 指定，不再按面板类型选择
- MIUI DRM notifier（`mi_drm_register_client`）→ 改用系统 sleep 的 `dev_pm_ops`，
  因此**显示息屏不会挂起触摸**，只有系统 suspend 才会；需要息屏联动时请在后续版本补 notifier
- touch boost / `xiaomi_touch`（game mode、edge filter、panel orientation、tap stability 等）
- 手写笔（WGP stylus）输入设备、笔充电 notifier、笔固件下载
- 手势唤醒 / 双击亮屏（`WAKEUP_GESTURE`、`device_init_wakeup`、`enable_irq_wake`、
  `dsi_panel_doubleclick_enable`）
- 充电器模式判断（`nvt_off_charger_mode`，原为 `late_initcall` 直接跳过 probe）、power_supply notifier
- ESD 定时检查与 WDT 固件重载（`nvt_esd_check_func`）；崩溃包只告警，不自动重刷
- SW reset（`0x55`/`0xAA`）、`nvt_clear_fw_status`/`nvt_check_fw_status`（非 hw_crc 路径才需要）

## 需要的 DTS 属性

参考 4.19 enuma 节点（`enuma-sm8250.dtsi:278-316`）：

```dts
&qupv3_se4_spi {
	status = "ok";
	novatek@0 {
		compatible = "novatek,NVT-ts-spi";
		reg = <0>;
		spi-max-frequency = <19200000>;

		/* 任选其一：interrupts = <...>，或沿用 vendor 的 irq gpio */
		novatek,irq-gpio = <&tlmm 39 0x2001>;
		/* 仅当面板 RESET 由 AP 控制时提供，否则走 SPI eng reset */
		/* novatek,reset-gpio = <&tlmm 75 0x00>; */

		novatek,swrst-n8-addr   = <0x03F0FE>;
		novatek,spi-rd-fast-addr = <0x03F310>;	/* 可选，缺省 0 = 不使用 */

		/* 必需：IC 无 flash，必须 host-download；也可写在 cfg_0 子节点里 */
		novatek,fw-name = "novatek_nt36523_fw01.bin";

		pinctrl-names = "pmx_ts_active", "pmx_ts_suspend";
		pinctrl-0 = <&ts_cs_active>;
		pinctrl-1 = <&ts_cs_suspend>;

		/* 本驱动忽略，保留给后续迁移：pen-support / wgp-stylus /
		   mp-support-dt / touch-game-param-config* / config-array-size / cfg_N */
	};
};
```

- `novatek,fw-name` 缺失时 probe 直接失败并打印明确错误。
- 固件文件需由设备环境提供，并位于内核 firmware 搜索路径。
  本仓库不分发固件二进制；文件名应与 DT 的 `novatek,fw-name` 一致。
- 驱动会强制 `SPI_MODE_0` / 8 bit，并要求 master 支持全双工。

## 接入

本目录自带 `Makefile`（`obj-$(CONFIG_TOUCHSCREEN_NOVATEK_NT36523_SPI) += nt36523.o`），
由构建脚本接入 `drivers/input/touchscreen/Makefile`：

```make
obj-$(CONFIG_TOUCHSCREEN_NOVATEK_NT36523_SPI) += novatek_nt36523/
```

构建脚本接入的 Kconfig 符号为 `TOUCHSCREEN_NOVATEK_NT36523_SPI`（`depends on SPI && INPUT_TOUCHSCREEN`,
`FW_LOADER`），模块名 `nt36523.ko`。
目录布局已验证：`obj-m += novatek_nt36523/` + 目录内 `obj-m += nt36523.o` 可正常编译链接。

## 已知风险 / 未验证项

1. **未上机验证**。仅做了编译验证：`make O=out-enuma-6.6 M=<copy> W=1 modules`（clang 16）通过，
   `checkpatch.pl --strict -f` 0 error / 0 warning。
2. 固件下载从 vendor 的「probe 后 100ms 的 delayed work」改为 **probe 内同步执行**（约 1～2 秒，
   63 KiB/page @19.2MHz + 重试），probe 时间变长；resume 每次都重刷固件（vendor 行为），
   resume 延迟相应增加。
3. 本树 `struct spi_driver.remove` 是 `void` 且所有资源都是 devm 管理，故未提供 `.remove`
   （也就没有空函数）。若 rebase 到 `int (*remove)` 的树，需要补一个显式 remove。
4. cascade 镜像解析分支、`TX_AUTO_COPY` / `SPI_DMA_TX_INFO` 流程按 vendor 代码实现；
   只对 enuma 真实固件（16 个 section、2 个非零 ILM/DLM + 2 个 info 块）做过离线核对，
   未在芯片上确认第二个 header 的语义。
5. 硬件 CRC 结果寄存器（`BLD_ILM_DLM_CRC_ADDR`、`R_ILM_CHECKSUM_ADDR` 等）不读回——
   vendor 也只打印日志；下载成功与否以固件是否走到 `RESET_STATE_INIT` / `REK` 为准。
6. 分辨率完全取自固件 fw info；vendor 的 1600×2560 兜底未保留，fw info 损坏时 probe 失败而不是
   用默认值继续。
7. 触摸挂起只跟随系统 suspend；息屏（DRM blank）不触发挂起，见「未迁移」。
8. `novatek,irq-gpio` 通过 `devm_gpiod_get_optional(dev, "novatek,irq", ...)` 解析，依赖
   gpiolib 对 `<con_id>-gpio` 的兼容命名；若后续 DTS 改成标准 `interrupts`，走 `spi->irq`。
