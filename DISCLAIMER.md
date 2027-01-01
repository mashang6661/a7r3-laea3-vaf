# 免责声明 / Disclaimer

## 中文

本项目是独立的逆向工程与互操作研究，与 Sony、Zeiss 或其他厂商无关联，也未获其认可。

仓库不包含 Sony 固件、专有代码、密钥或绕过签名的工具。固件只能合法获取并用于自己的设备。

补丁会影响实时控制链路。即使采用纯 RAM、Fail-Closed 与可还原设计，也不能保证所有硬件、模式和电源状态安全。风险包括黑屏、死机、马达持续动作、电量耗尽、录像失败和数据损失。

确认 `restore ... ret=0` 前不要关机、拔线或拆电池。异常时关机并取出电池至少 10 秒。

项目按“现状”提供，不附带明示或暗示担保。使用者自行承担风险并遵守当地法律和保修条款。

## English

This is independent reverse-engineering and interoperability research, not affiliated with or endorsed by Sony, Zeiss, or any other manufacturer.

The repository contains no Sony firmware, proprietary code, keys, or signature-bypass tools. Obtain firmware lawfully and use it only with devices you own.

Patches affect real-time control paths. RAM-only writes, fail-closed checks, and rollback do not guarantee safety across every device, mode, or power state. Risks include black screens, hangs, continuous motor activity, battery drain, recording failure, and data loss.

Do not power off, unplug, or remove the battery until `restore ... ret=0` is confirmed. On any anomaly, power off and remove the battery for at least 10 seconds.

The project is provided “as is”, without express or implied warranty. Users accept the risks and remain responsible for local law and warranty terms.

