# Strontium for LeviLamina

**Android 版** · [使用说明与实测（英文 / 日文）](https://github.com/sh-ayu/Strontium/blob/v1.0.2/android/README.md) · 适用于 Minecraft 1.26.71.1 / ARM64 / LeviLauncher。以下内容为 Windows 版说明。

[English README (README.md)](README.md) · [日本語版 README (README.ja.md)](README.ja.md)

一款面向 **Minecraft: Bedrock Edition**（**LeviLamina Client 26.60.x**）的原生 C++20 客户端渲染优化模组。  
Strontium 通过剔除被方块遮挡或位于视野外的实体、方块实体、粒子与名称标签，在不改变游戏逻辑、不向服务器发包的前提下降低 CPU 与 GPU 负载；同时提供面向低配电脑与高负载场景的可选地形子区块与视觉限制开关。

如果喜欢 Strontium，欢迎在 GitHub 上点个 Star，让更多玩家发现它。

---

## 兼容性

- **Minecraft: Bedrock Edition**：`1.26.60.5`（Windows x64）
- **LeviLamina Client**：`26.60.x`（`26.60.14` 或更高版本）
- **ModMenuBE**：内置 `modmenu.json`（支持 `en_US`、`ja_JP`、`zh_CN`、`zh_TW`，修改即时生效无需重启）
- **多人联机 / 外部服务器**：纯客户端实现。命令（`/stro`、`.stro`）均在本地拦截处理，不会发送给远程服务器。
- **Vibrant Visuals 与光影兼容**：
  - 开启 Vibrant Visuals 时会保留被遮挡实体的阴影，仅对完全黑暗处（天空光为 0 且方块光为 0）的隐藏实体跳过动画准备。
  - 检测到 **Arke** 光影包启用时自动暂停隐藏实体准备跳过。

---

## 主要功能

### 默认开启（画质无损）
- **五平面相机视锥剔除**：在射线检测与动画准备之前，直接跳过镜头后方以及左右、上下视野外的实体、方块实体（箱子、告示牌、旗帜等）与粒子发射器。
- **距离自适应遮挡剔除**：基于帧内方块缓存与按距离自适应的采样间距，对被不透明方块遮挡的实体和方块实体进行遮挡判定，并跳过隐藏实体的动画 / Molang 准备。
- **实体与粒子距离剔除**：按类别限制渲染距离（生物 `128`、掉落物 / 经验球 `64`、投射物 `64`、粒子 `96`；玩家与 Boss 默认不受限制）。
- **名称标签剔除**：自动跳过已被剔除实体的名称标签文本提取。
- **禁用 Windows EcoQoS 电源节流**：防止 Windows 电源节流拖慢游戏进程（`system.disablePowerThrottling: true`）。

### 可选功能（默认关闭）
- **同时渲染实体上限**（`entityCulling.maxVisibleEntities`）：按距离由近到远仅渲染前 N 个实体（不包含自身、坐骑与受保护实体），适合刷怪塔与低配电脑。
- **地形子区块限制**（`terrain.*`）：
  - `maxBelowDepth`：仅跳过低于 `min(当前Y, 64) - N` 的深层地下子区块，高处俯瞰时保留山谷、海面与山峰。
  - `maxVerticalDelta`：跳过与镜头高度差超过 N 方块的上下子区块。
  - `maxDistance`：在不卸载区块的前提下限制地形渲染距离。
  - `foliageDistance`：保留不透明地形、树叶与水面，仅跳过 N 方块以外的草与花层。
- **视觉省略开关**（`visuals.*` / `particleCulling.disableAll`）：可按需关闭全部粒子、雨滴飞溅更新、天空渲染、实体名称标签或实体附加特效通道。
- **高级选项**（编辑 `config.json` 后执行 `.stro reload`）：
  - `entityCulling.animationThrottle`：降低远处生物的动画更新频率，移动仍保持流畅。
  - `occlusion.reuseBlockers`：视角未变化时，优先复查上次遮挡目标的方块。
  - `system.fastGpuSubAllocator`（实验性）：加快 GPU 顶点缓冲区的空闲区域管理。关闭后需要重启游戏，该挂钩会保留到游戏退出。
  - `terrain.prefetchChunk`、`system.prefetchBacking`（实验性）：仅进行内存预取，不改变渲染内容。

---

## 旧版 Windows 基准测试

以下数据来自 v1.1.0 之前的版本。OFF 和 ON 比较的是同一版本内的设置，无法反映从 v1.0.2 升级后的性能变化。

在 Minecraft Bedrock `1.26.60.05`（Windows x64）上使用内置交替基准命令（`.stro bench 30`，6 轮 OFF/ON 交替）测得：

| 场景与设置 | OFF | ON | 提升 |
| --- | ---: | ---: | ---: |
| **墙后密集生物**（默认设置，画质无损） | `142.9 FPS`（1% low `92.9`） | `160.2 FPS`（1% low `98.6`） | **`+12.1%`** |
| **Vibrant Visuals・无光洞穴**（默认设置） | `100.2 FPS`（1% low `59.4`） | `110.6 FPS`（1% low `62.2`） | **`+10.4%`** |
| **地表 / 山地（保持 15 区块）**（`maxBelowDepth: 48`、`foliageDistance: 96`） | `144.5 FPS`（1% low `90.7`） | `159.7 FPS`（1% low `98.7`） | **`+10.5%`** |
| **地表开启地形限制**（`maxBelowDepth: 24`、`maxDistance: 96`、`foliageDistance: 64`） | `148.9 FPS`（1% low `104.3`） | `179.0 FPS`（1% low `107.0`） | **`+20.2%`** |
| **开阔地带・少量生物**（默认设置，画质无损） | `121.9 FPS` | `121.7 FPS` | `-0.2%`（误差范围内） |

> 实际提升取决于场景中被遮挡 / 视野外实体数量以及地下 / 远处地形层数量。

---

## 安装方式

### 通过 Lip（LeviMC）安装
```bash
lip install github.com/sh-ayu/Strontium
```

### 手动安装
1. 为 Minecraft Bedrock `1.26.60.5` 安装 **LeviLamina Client**（`26.60.x`）。
2. 从 GitHub Releases 下载 `Strontium-client-windows-x64.zip`。
3. 将压缩包内的 `Strontium` 文件夹解压至 `<实例目录>/mods/Strontium/`。
4. 启动游戏，首次运行将自动生成 `mods/Strontium/config/config.json`。

---

## 自适应性能

在 ModMenu 中开启自适应性能（默认关闭），即可根据游戏帧率调整植被细节距离、粒子距离和生物动画更新频率。默认目标为 120 FPS，最高降载等级为 3。生物与物品、地形的渲染距离可分别选择是否自动调整。使用 `.stro stats` 查看当前等级，关闭功能即可恢复原设置。

## 命令说明

支持 `/` 与 `.` 前缀（`/stro`、`.stro` 等），全部在客户端本地执行：

| 命令 | 说明 |
| --- | --- |
| `/stro` 或 `/stro status` | 查看当前启用状态与设置摘要 |
| `/stro on` / `/stro off` / `/stro toggle` | 本次会话临时开 / 关 Strontium |
| `/stro reload` | 从磁盘重新加载 `config.json` |
| `/stro stats` | 显示并记录每帧剔除、耗时与 RenderDragon 统计 |
| `/stro bench [秒数]` | 交替测量 OFF/ON 的帧率、内置服务器 TPS 和服务端 Level::tick 平均耗时（每组默认 10 秒） |
| `/stro diagnose [秒数]` | 一键输出统计 + UI 耗时 + 采样性能报告 |

---

## 许可证

MIT License — 详见 [LICENSE](LICENSE)。
