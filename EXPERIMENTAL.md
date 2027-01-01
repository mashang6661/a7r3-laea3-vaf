# v1-beta 实验清单与风险 / Experimental Manifest and Risks

本版本不是稳定版。节拍器由 Linux 线程控制 Sony RTOS 共享状态；相机待机可能不清除 RAM。

This is not stable. Pacer builds use a Linux thread to control state shared with Sony RTOS; camera standby may retain RAM.

## 使用要求 / Requirements

1. 屏幕正常、视频 AF-C，且相位引擎已就绪后才加载。/ Load only when the screen works, Movie AF-C is active, and the phase engine is ready.
2. 用完先卸载并确认 `restore ... ret=0`、`RMMOD_RC_0`、`(none)`。/ Unload first and verify `restore ... ret=0`, `RMMOD_RC_0`, and `(none)`.
3. 黑屏、频闪或马达不停时立即卸载；否则关机并取电池至少 10 秒。/ On a black screen, flicker, or persistent motor activity, unload immediately; otherwise power off and remove the battery for at least 10 seconds.

## 产物 / Artifacts

| 文件 / File | 状态 / Status | 结果 / Result | 风险 / Risk |
| --- | --- | --- | --- |
| `v7f_300_1500.ko` | 有条件可用 / Conditionally usable | 自动追焦与半按可用，较慢 / Tracking and half-press worked; slow | 必须先卸载再关机 / Must unload before power-off |
| `v7f_pacer_500_500.ko` | 仅遥测 / Telemetry only | 更快 / Faster | 直接关机再开可能黑屏 / Off/on may black-screen |
| `quarantined/` | 隔离 / Quarantined | 失败中间版本 / Failed intermediates | 不要加载 / Do not load |

## 已排除路线 / Rejected Approaches

- 固定或伪造全局/物理 AF 命令。/ Pinning or forging global/physical AF commands.
- 长期锁定 `AF_OBJ+0x1b2`。/ Latching `AF_OBJ+0x1b2`.
- Linux 线程运行时热切代码。/ Runtime code switching by a Linux thread.
- Cortex-A9 计时器 cave 在 RTOS 中触发未定义异常。/ The timer cave raised an undefined exception in RTOS.

## 下一步 / Next Step

将调度移入 Sony RTOS 原生回调，并通过“开机→自动追焦→关机→再开机→自动恢复”的完整验证后才进入 `v1`。

Move scheduling into a native Sony RTOS callback. A build enters `v1` only after full boot → tracking → power-off → boot → recovery validation.

