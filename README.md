# A7R3 LA-EA3 Video AF Research

ILCE-7RM3（固件 v3.10）+ LA-EA3 + SSM/SAM A 口镜头的纯 RAM 视频相位对焦研究。

本项目不会修改 Flash。所有补丁都在运行时写入相机 RAM；卸载模块、断电或取出电池后恢复原厂状态。

> [!WARNING]
> 这是面向研究者的实验项目，不是 Sony 官方产品。错误操作可能导致黑屏、镜头马达持续工作、电量耗尽或相机死机。请先阅读 [DISCLAIMER.md](DISCLAIMER.md)。不要在带电状态下直接拔线；出现异常时关机并取出电池至少 10 秒。

## 当前结果

### v1 / v5e 稳定基线

[`a7r3_laea3_vaf_v5e.ko`](artifacts/v1/a7r3_laea3_vaf_v5e.ko) 是当前建议保留的稳定基线。

- 23 个原地补丁位点，共 80 字节；
- 不包含 Linux 节拍线程、代码 cave 或关机热切换逻辑；
- 拍照原生 PDAF 保持正常；
- 视频 AF-C 下轻按半快门可进入相位 AF；
- 视频焦点框仍未恢复；
- 无半按时不会产生原生连续自动追焦请求。

真机日志确认的视频半按链路：

```text
0207 -> 024d
AF_OBJ+0x1a4 = 1
State 0 -> 5 -> 7
g206f4 = 2
松开后返回 0207
```

冷启动或重新加载后，Layer 1 能力字段可能需要重新挂载镜头或轻按一次半快门完成协商。

### v1-beta / 节拍器实验

`v1-beta` 是预发布实验，不应作为日常固件使用。

- `a7r3_laea3_v7f_300_1500.ko`：已实机观察到无半按自动追焦，同时保留半按；但节拍线程在相机待机 RAM 中继续运行，**关机前必须先卸载模块**。
- `a7r3_laea3_v7f_pacer_500_500.ko`：更快节拍，只完成短时遥测验证；直接关机可能导致再次开机黑屏。
- `quarantined/`：失败或未验证的中间版本，仅用于审计，**不要加载**。

详细风险与卸载要求见 [`v1-beta` 分支的 EXPERIMENTAL.md](https://github.com/mashang6661/a7r3-laea3-vaf/blob/v1-beta/EXPERIMENTAL.md)。测试节拍器后，关闭相机电源前必须先在主机端卸载模块并确认：

```text
restore ... sites ret=0
RMMOD_RC_0
(none)
```

## 已确认的硬件与环境

- Sony ILCE-7RM3，固件 v3.10（build `37113_08.2019110603`）；
- Sony LA-EA3；
- Carl Zeiss Vario-Sonnar T* 24-70mm F2.8 ZA SSM；
- Linux 内核 ABI 标记 `3.0.27_nl-rt106+ SMP preempt mod_unload ARMv7`；
- 通过 `a7r3-ram-extension-menu` 的 USB Service Mode 工具链加载。

其他 SSM/SAM 镜头可能可用，但尚未系统验证。原生 E 口镜头与 LA-EA2/4/5 不属于本项目的目标组合。

## 仓库内容

```text
src/                 补丁表、纯 RAM 模块、只读遥测记录仪
tools/               构建校验与 USB 注入脚本
artifacts/v1/        v1 稳定基线二进制（实验产物仅位于 v1-beta 分支）
```

仓库不包含 Sony 固件或专有二进制内容。使用本地合法获取的固件进行只读离线校验和加载。

## 构建与校验

```powershell
python -m venv .venv
.\.venv\Scripts\python -m pip install ziglang
.\.venv\Scripts\python tools\build_laea3_kmod.py --verify-avcam <合法的 av-cam.bin>
```

构建器会：

1. 校验全部补丁位点的原字节；
2. 生成 ARM32 ELF 内核模块；
3. 检查元数据、重定位与未解析符号；
4. 反向还原并比较 SHA-256；
5. 失败时由模块执行 Fail-Closed 原字节检查，不写入不匹配的固件。

## 使用边界

- 仅支持上述 ILCE-7RM3 v3.10；其他固件会因原字节不匹配而拒绝加载。
- 必须使用纯 RAM 加载路径；不要将本仓库内容写入 Flash。
- 视频测试建议使用 M/S 固定光圈，避免 LA-EA3 机械光圈机构频繁动作。
- 节拍器版本仍存在电源管理缺陷；在原生 RTOS 调度完成前，必须先卸载再关机。
- 拍摄前请确认模块状态、电量与恢复路径。

## 持续改进

项目仍在持续研究：

1. 用原生 E 口镜头采集无半按视频 AF-C 的参考日志；
2. 追踪自动 AF 请求的真正上游生产者，避免外部节拍器；
3. 将调度完全放入 Sony RTOS 原生周期回调，实现待机关机/开机自然暂停与恢复；
4. 验证更多 SSM/SAM 镜头和视频格式；
5. 在安全门控完善前，`v1` 继续只代表半按相位 AF 稳定基线。

欢迎提供可复现的只读日志、反汇编证据和硬件测试结果。

