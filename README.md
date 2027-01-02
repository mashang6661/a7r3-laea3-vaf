# A7R3 LA-EA3 视频相位对焦研究 / Video AF Research

ILCE-7RM3 v3.10 + LA-EA3 + SSM/SAM A 口镜头的纯 RAM 视频相位对焦研究。/ Pure-RAM video phase-AF research for ILCE-7RM3 v3.10 with LA-EA3 and SSM/SAM lenses.

> **警告 / Warning**
> 这是非官方研究项目。错误使用可能导致黑屏、马达持续工作或死机；异常时关机并取出电池至少 10 秒。/ This is unofficial research. Misuse may cause a black screen, continuous motor activity, or a hang. Power off and remove the battery for at least 10 seconds on any anomaly.

## 当前结果 / Current Results

### v2-beta / 原生 RTOS 视频自动追焦（v6b）/ Native RTOS Video AF-C (v6b)

[`a7r3_laea3_vaf_v6b.ko`](artifacts/v2-beta/a7r3_laea3_vaf_v6b.ko)：28 sites / 94 B，纯原生 RTOS `LC_MovieAF` + `0x63d004e8` 直发 `msg 0x1D` 通路，零节拍线程、零代码 cave、零运行期热切换。/ 28 sites / 94 B, using the native RTOS `LC_MovieAF` path and direct `msg 0x1D` dispatch via `0x63d004e8`, with zero pacer threads, code caves, or runtime hot-swapping.

- 实机已确认无半按视频连续相位自动追焦生效。/ Confirmed on hardware: autonomous continuous phase-detect Movie AF-C works without holding half-press.
- 已知待修问题 / Known issues：
  - 直接拨电源开关关机再开需等待约 10 秒才恢复画面（开机后补丁仍保留在内存且自动追焦有效）。/ Direct power-switch off/on takes ~10 s to show the screen (the patch remains resident and AF-C stays active).
  - 进入机身「省电模式（Power Save）」后会黑屏且无法唤醒操作，需拔插电池恢复（当前请调长省电时间或避免触发自动休眠）。/ Entering camera Power Save mode causes an unresponsive black screen requiring battery removal (temporarily extend or avoid Power Save).

### v1 / v5e 稳定基线 / Stable Baseline

[`a7r3_laea3_vaf_v5e.ko`](artifacts/v1/a7r3_laea3_vaf_v5e.ko)：23 sites / 80 B，无节拍线程、代码 cave 或运行时切换。/ 23 sites / 80 B, with no pacer thread, code cave, or runtime switching.

- 拍照 PDAF 正常；视频半按可进入相位 AF。/ Still-image PDAF works; Movie half-press enters phase AF.
- 视频焦点框尚未恢复，无半按时不会自动追焦。/ The Movie focus frame remains unresolved, and there is no autonomous tracking without half-press.

确认链路 / Verified chain:

```text
0207 -> 024d -> AF_OBJ+0x1a4=1 -> State 5/7 -> g206f4=2
release -> 0207
```

冷启动后可能需要重装镜头或轻按半快门完成协商。/ A cold start may require re-seating the lens or one half-press.

### v1-beta / 节拍器实验 / Pacing Experiments

`v1-beta` 是预发布实验，不应用于日常拍摄。/ `v1-beta` is a pre-release and is not for normal shooting.

- `v7f_300_1500`：实机观察到自动追焦与半按，但关机前必须卸载。/ Observed autonomous tracking and half-press, but unload before power-off.
- `v7f_pacer_500_500`：更快，仅短时遥测验证，直接关机再开可能黑屏。/ Faster, short-run telemetry only; direct off/on may black-screen.
- `quarantined/`：失败版本，仅用于审计，不要加载。/ Failed builds kept for audit only; do not load.

风险和卸载步骤见 [`v1-beta` 的 EXPERIMENTAL.md](https://github.com/mashang6661/a7r3-laea3-vaf/blob/v1-beta/EXPERIMENTAL.md)。/ See [EXPERIMENTAL.md on `v1-beta`](https://github.com/mashang6661/a7r3-laea3-vaf/blob/v1-beta/EXPERIMENTAL.md).

关闭相机前必须确认 / Confirm before power-off:

```text
restore ... sites ret=0
RMMOD_RC_0
(none)
```

## 环境 / Environment

- ILCE-7RM3 v3.10，build `37113_08.2019110603`；LA-EA3；Zeiss 24-70 F2.8 ZA SSM。
- ILCE-7RM3 v3.10 build `37113_08.2019110603`; LA-EA3; Zeiss 24-70 F2.8 ZA SSM.
- Linux ABI `3.0.27_nl-rt106+ SMP preempt mod_unload ARMv7`；通过 `a7r3-ram-extension-menu` USB Service Mode 加载。
- Linux ABI `3.0.27_nl-rt106+ SMP preempt mod_unload ARMv7`; loaded via `a7r3-ram-extension-menu` USB Service Mode.
- 不包含 Sony 固件或专有二进制。/ No Sony firmware or proprietary binaries are included.

## 构建 / Build

```powershell
python -m venv .venv
.\.venv\Scripts\python -m pip install ziglang
.\.venv\Scripts\python tools\build_laea3_kmod.py --verify-avcam <合法的 av-cam.bin / lawful av-cam.bin>
```

构建器执行原字节校验、ARM32 ELF 检查、反向还原和 SHA-256 验证。/ The builder performs pre-image checks, ARM32 ELF validation, reverse restoration, and SHA-256 verification.

## 边界 / Boundaries

- 仅 ILCE-7RM3 v3.10；纯 RAM；不得写 Flash。/ ILCE-7RM3 v3.10 only; RAM-only; never write Flash.
- 建议 M/S 固定光圈，减少机械光圈动作。/ Prefer M/S fixed aperture to reduce mechanical aperture activity.
- 节拍器不是稳定功能；关机前必须卸载。/ Pacing is experimental; always unload before power-off.

## 持续改进 / Ongoing Work

继续采集原生 E 口参考日志、追踪自动 AF 请求源、将调度迁入 Sony RTOS 原生回调，并验证更多镜头和视频格式。

Work continues on native E-mount reference traces, the automatic AF request source, RTOS-native scheduling, and validation across more lenses and Movie formats.

