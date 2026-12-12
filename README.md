# enuma Android 15 GKI 6.6 build

小米平板 5 Pro 5G（`enuma` / SM8250）Android 15 GKI 6.6 移植的独立公开构建仓库。

这里保存内核补丁、设备树和驱动源码，以及 GitHub Actions 构建流程。每次构建从固定的 Android Common Kernel 提交开始，不依赖任何私有仓库或仓库密钥。

## 使用 GitHub Actions

打开 **Actions → Build Android 15 GKI 6.6 for enuma → Run workflow**。默认会构建内核、全部配置的模块，以及外置 SDE 显示与 KGSL GPU 模块，并运行模块 CRC 和 Android STG ABI 检查。

`checks_only` 只检查源码；`dtb_only` 只构建设备树。完整构建请保留 `build_modules=true` 和 `abi_check=true`。

标准 GitHub 托管 runner 在公开仓库的计费规则适用；任务能否开始以实际 Actions 状态为准。

## 构建产物

成功运行的 `enuma-android15-gki-6.6-*` artifact 包含：

- 原始 ARM64 `Image` 和 `Image.gz`。
- `sm8250-xiaomi-enuma.dtb`。
- 本次内核版本对应的签名模块归档 `enuma-vendor-modules.tar.xz`。
- `.config`、`Module.symvers`、构建 SHA-256 和模块 CRC 检查日志。
- 启用 `abi_check` 时的过滤后 Android STG 图、对比报告和校验值。

模块签名密钥在每次构建中生成。签名私钥不进入缓存或 artifacts。固件二进制、原厂 boot/vendor_boot 镜像、设备备份和实机日志不在本仓库中；运行时继续使用设备已有的原厂固件。触摸模块源码使用 `request_firmware()` 请求 `novatek_nt36523_k81_fw01.bin`，该文件也由设备环境提供。

Actions 生成内核与模块，不自动打包或刷写 boot 镜像。

## 固定源码与许可证

- ACK：[`android15-6.6` / `ae01bac6d1d443381b039cd00c15a94501dd6c94`](https://android.googlesource.com/kernel/common/+/ae01bac6d1d443381b039cd00c15a94501dd6c94)。
- SDE 显示驱动：CodeLinaro `DISPLAY.LA.5.0.r1-08300-pakala.0`，包含 Kona 7 nm PLL 回迁及 ACK 兼容修改。
- KGSL：CodeLinaro `GRAPHICS.LA.15.0.r1-08000-pakala.0`，包含 A650、原厂用户态接口和 ACK 兼容修改。
- 设备适配：内核补丁和 `overlay/` 中的 enuma 移植代码；第三方版权和逐文件许可证保留。

详细来源见 [SOURCES.md](SOURCES.md)。适用的 GPL v2 及 syscall exception 见 [COPYING](COPYING)、[许可证目录](LICENSES/)，显示驱动的附加声明见 [NOTICE](display-drivers/NOTICE)。

## 当前实机状态

截至 2026-12-12，包含这里 LLCC/KGSL 修复的本机构建已通过如下验证：

- 临时引导原厂 HyperOS，原始 `/system/bin/init second_stage` 作为全局 PID 1。
- 内部 UFS、原厂逻辑分区和真正加密的 F2FS `/data`，带 `inlinecrypt`。
- 原厂面板输出和背光；KGSL 首次打开返回 A650 芯片 `0x06050002`、`mmu=1`。
- 14 个匹配启动模块，独立模块 CRC 与过滤后 STG 对比通过。

原厂 HyperOS 的 `sys.boot_completed=1` 尚未达成。SurfaceFlinger 进程已启动，但 Android 服务注册及剩余硬件适配仍在排查。这里是移植开发构建，完整启动结果与构建校验分别记录。
