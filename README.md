# OK-EF Lite (`ok-ef-lite`)

<p align="left">
  <a href="https://github.com/AliceJump/ok-ef-lite/releases/latest"><img src="https://img.shields.io/github/v/release/AliceJump/ok-ef-lite?style=flat-square&color=E5C030" alt="Latest Release"></a>
  <a href="https://github.com/AliceJump/ok-ef-lite/actions/workflows/build.yml"><img src="https://img.shields.io/github/actions/workflow/status/AliceJump/ok-ef-lite/build.yml?branch=main&style=flat-square" alt="Build & Test"></a>
  <a href="https://github.com/AliceJump/ok-ef-lite/blob/main/LICENSE"><img src="https://img.shields.io/badge/license-AGPL--3.0-blue?style=flat-square" alt="License: AGPL-3.0"></a>
  <img src="https://img.shields.io/badge/platform-Windows%2010%2F11%20x64-0078D6?style=flat-square" alt="Windows x64">
  <img src="https://img.shields.io/badge/C%2B%2B-20%20%7C%20Direct2D%20%7C%20AVX2-222222?style=flat-square" alt="C++20 Direct2D AVX2">
</p>

[`ok-end-field`](https://github.com/AliceJump/ok-end-field) 的纯原生 **C++20 + Win32 + Direct2D 1.3 + DirectWrite + AVX2 量化神经推理** 全量用户态重构版。

在 **100% 移植全部 35 项纯用户业务任务与实时触发器、逐比特保留 PP-OCR Q8 识别精度并还原 Endfield Tactical UI 视觉设计** 的前提下，彻底剥离 Python / PySide6 / QtWebEngine / OpenVINO / ONNXRuntime / OpenCV 等 `1,355.5 MiB` 外部运行时依赖与 21 项开发者调试脚本，整套便携发行包（含主程序、固实资产包与三套神经网络模型）解压后总计仅 **`13.13 MiB` (`13,765,935` 字节)**，编译为 **零第三方 DLL** 的静态单文件 `ok-ef-lite.exe` (`1.25 MiB`)。

> **免责声明**：本软件为开源外部视觉辅助工具，仅通过操作系统标准窗口图形捕获（WGC / PrintWindow / BitBlt）与键鼠消息接口交互，**不读取、不注入、不修改任何游戏进程内存或游戏文件**。请遵守游戏服务条款并自行承担使用风险。

![OK-EF Lite 战术控制台全景动态交互](docs/gifs/hero-overview-tour.gif)

> 纯原生 Direct2D 1.3 + DirectWrite 实时渲染实机录制（零 Qt / WebEngine 依赖）—— 完整色彩规范、动态交互拆解与六大工作区高清图鉴详见 [**`docs/UI_GUIDE.md`**](docs/UI_GUIDE.md)。

## 快速开始

1. 前往 [**Releases 页面**](https://github.com/AliceJump/ok-ef-lite/releases/latest) 下载 `ok-ef-lite-v0.3.0-win-x64.zip` 并解压至任意纯英文或中文路径。
2. 将游戏设置为 **16:9 窗口化或无边框窗口**（支持 `1280×720` / `1600×900` / `1920×1080` / `2560×1440` / `3840×2160` 及任意 16:9 尺寸，自动兼容 `100%~250%` 系统 DPI 缩放）。
3. 双击启动 `ok-ef-lite.exe`（若游戏以管理员权限运行，请同样以管理员权限启动本程序以确保后台键鼠消息正常投递；默认全局启停热键为 `F9`）。

## 版本演进与体积对比 (`v0.3.0`)

| 维度 | 原版 `ok-end-field` (Python + Qt6 + OpenVINO/ORT) | `ok-ef-lite v0.3.0` (纯用户全量原生 C++20 版) |
| --- | --- | --- |
| 解压后总大小 | `1,355.50 MiB` (`1,421,372,570` B) | **`13.13 MiB` (`13,765,935` B，体积缩减 99.03%)** |
| 主程序 `ok-ef-lite.exe` | Python 3.12 + 数百个三方 `.dll` / `.pyd` | **`1.25 MiB` (`1,310,208` B，`/MT` + `/GR-` + LTCG，0 个第三方 DLL)** |
| 固实资产包 `okef.pak` | 原始 2K/4K 全屏截图 + 散落 JSON / PNG / 字体 | **`1.63 MiB` (`1,712,452` B，`267` 项条目、`245` 项可达模板固实 `OEFT`、8 张 `OEFL` 稀疏导航网格与 PP-OCR 词表)** |
| 神经网络推理引擎 | OpenVINO (~320 MB) + ONNXRuntime (~145 MB) | **内置零依赖 AVX2 `OknnEngine` + `10.25 MiB` `OKAPNL01` 模型（YOLOv8 Q4 `4.19 MiB` + PP-OCR `det`/`rec` Q8 零损 `1.73 MiB` + `4.32 MiB`）** |
| 业务覆盖范围 | 35 项用户业务任务 + 21 项内部开发标定脚本 | **35/35 项纯用户业务任务与大世界触发器 100% C++20 原生状态机闭环（零开发调试冗余）** |

## 界面设计与动态交互预览

`ok-ef-lite` 基于系统原生 Direct2D 1.3、DirectWrite 内存字体加载器（直接从 `okef.pak` 内存映射读取 `Saira.ttf`，零磁盘释放）与 Windows 11 DWM 无边框阴影框架，1:1 复刻了 **Endfield Tactical UI** 的三色顶栏条（`#FF00F0` / `#FFFA00` / `#00FFA2`）、右下 `45°` 矢量切角图元、地形等高线暗纹及全套高帧率微交互（详见 [**界面与动态交互完整图鉴**](docs/UI_GUIDE.md)）：

### 1. `280ms` 信号黄贝塞尔擦除 · `[👁]` 悬浮参数树 · `520px` 战术参数抽屉

按钮悬停采用 `cubic-bezier(0.7, 0.0, 0.2, 1.0)` 双裁剪层实时反转底色与文字色；悬停任务行右侧 `[👁]` 即时浮出 `256px` 条件参数概览树；点击「`调整参数`」或「`一条龙设置`」从右侧滑出 `520px` 独立滚动抽屉，支持 `ESC`/遮罩收起与原子落盘 Toast 反馈：

![日常一条龙流水线与战术抽屉动态交互](docs/gifs/daily-pipeline-drawer.gif)

### 2. 实时条件轮换 `AST` 模态构建器与浮动战斗决策监视窗

在 `03 · OPERATIONS → AUTO · 自动战斗` 中可视化编排 `ATOM / ALL / ANY / NOT` 实时条件语法树（`link`、`ult1~4`、`skill>=1.0~3.0`），并可呼出 `380×330` 置顶无边框 **实时战斗决策窗口** 监看三段技能槽位、终结技/连携就绪态与动作时间线：

![战斗条件轮换 AST 编辑器与实时战斗决策窗口](docs/gifs/combat-ast-and-hud.gif)

### 3. 免重启深浅双色主题热切 · 顶栏连接胶囊菜单 · 侧栏响应式折叠 (`212px ↔ 48px`)

顶栏连接胶囊一键导出脱敏诊断包或全部配置快照（`okef_configs_backup.json`）；支持 `Dark (#2D2D2B)` / `Light (#F4F4F2)` 零重启换肤，以及手动或窗口宽度 `< 1008px` 时自动折叠为 `48px` 数字战术窄轨：

![深浅主题热切、连接胶囊菜单与侧栏折叠交互](docs/gifs/theme-responsive-popover.gif)

<details>
<summary><b>展开查看全部六大战术工作区 1440×900 高清实机截图（<code>01 · SYSTEM</code> ~ <code>06 · PLUGINS</code>）</b></summary>

<br>

| `01 · SYSTEM`（`CAPTURE` 16:9 窗口锁定与基础选项） | `01 · SYSTEM`（`ACCOUNTS` 掩码手机号多账号与单账号覆写） |
| --- | --- |
| ![01 SYSTEM CAPTURE](docs/screenshots/ws01-system-capture.png) | ![01 SYSTEM ACCOUNTS](docs/screenshots/ws01-system-accounts.png) |

| `02 · DAILY`（深色战术主题 · 日常检查点卡片与双格策略标签） | `03 · OPERATIONS`（浅色战术主题 `#F4F4F2` · 大世界实时触发器） |
| --- | --- |
| ![02 DAILY MATRIX DARK](docs/screenshots/ws02-daily-matrix-dark.png) | ![03 OPERATIONS LIGHT](docs/screenshots/ws03-operations-light.png) |

| `04 · AUTOMATION`（计划任务与自定义键鼠/导航宏脚本） | `05 · LOGS & DIAG`（`okef.pak` CRC32 校验与 SHA-256 脱敏诊断导出） |
| --- | --- |
| ![04 AUTOMATION SCRIPTS](docs/screenshots/ws04-automation-scripts.png) | ![05 LOGS AND DIAG](docs/screenshots/ws05-logs-diagnostics.png) |

| `06 · PLUGINS`（JSON 扩展插件清单零重启挂载与独立开关） | 完整视觉规范与录制复现说明 |
| --- | --- |
| ![06 PLUGINS](docs/screenshots/ws06-plugins.png) | 详见 [**`docs/UI_GUIDE.md`**](docs/UI_GUIDE.md)，可通过 `python .\tools\record_demo.py` 在隔离沙盒目录重新渲染全部实机截图与动图。 |

</details>

## 全量原生功能矩阵（35 项纯用户任务 + 六大战术工作区）

1. **`01 · SYSTEM`（系统与环境）**
   - `CAPTURE` 窗口捕获探测（Windows Graphics Capture D3D11 直捕 / `PrintWindow` 后台渲染 / `BitBlt` 桌面捕获）
   - `GLOBAL` 全局配置子面板（战斗排轴、按键映射、动作间隔、地区建设、全局导航网格、视觉与世界定位）
   - `ACCOUNTS` 多账号手机号注册表（支持前 3 后 4 掩码手机号行匹配切号、单账号参数差异覆写、森空岛官方地图 `content` 滑索同步）
   - `NOTICE` SMTP 任务完成通知与脱敏附件、`SETTINGS` 深浅双色战术主题与多语言（简/繁/英/日）实时热切换、`ABOUT` 原生架构指标与社区入口
2. **`02 · DAILY`（日常一条龙流水线 · 20 项子任务编排）**
   - `DIJIANG` 帝江号：`LiaisonGiftTask`（联络站送礼）、`BoatOrganizeTask`（帝江号自动排班）、`BoatHarvestTask`（帝江号制造与线索收菜）
   - `COMBAT` 战斗日常：`DailyBattleTask`（日常清体力副本与理智药剂策略）、`DemoBattleTask`（干员试用关卡）、`DailyYingTuoTask`（日常影拓丰碑）、`DailyWarEchoTask`（日常战争回响）
   - `REWARDS` 奖励领取：`DailyRewardTask`（日常活跃奖励）、`ActivityRewardTask`（限时活动奖励）
   - `OTHERS` 领地与基建：`MailTask`（邮件收取）、`MatrixCleanTask`（基质自动化清理）、`DeliverySendTask`（运送委托领酬与转交）、`RegionalBuildTask`（据点货组兑换 + 弹性物资好友套利）、`EnvironmentMonitoringPhotoTask`（28 条武陵环境监测路线传送 + 3D 网格导航 + 工具轮盘自动对焦拍照）、`CraftWeaponTask`（武器基质合成）、`CreditCollectTask` / `CreditShopTask`（信用点收取与商店兑换）、`FarmRelatedTask`（畜牧与武陵城农田一键收种）、`DailyDeliveryTask`（日常运送委托）、`HomePointTask`（返回安全锚点）
   - 交互体验：支持 `520px` 右侧滑出参数抽屉、`256px` 参数概要悬浮预览窗与 7 分组一条龙启停编排
3. **`03 · OPERATIONS`（业务、副本与大世界触发器）**
   - `WORLD` 大世界实时触发器：`AutoCombatTask`（自动战斗）、`AutoPickTask`（白名单 + 黑名单野外自动拾取）、`AutoInteractionTask`（自动剧情跳过与交互）、`ItemNavigatorTask`（3D 物品罗盘方位/高度差置顶覆盖层 + 按住按键自动标记已收集）
   - `AUTO` 战术战斗调度器：内置伤害基线自动排轴、固定动作序列、`RotationAstModal` 实时条件语法树模态编辑器与 `CombatDecisionWindow` 浮动战斗决策监视窗（支持 `4K` 归一技能点槽位采样、连携/终结技高亮检测与 YOLOv8 `battle_end` 结算识别）
   - `DUNGEON` 独立副本：`BattleTask`、`YingTuoTask`、`WarEchoTask`、`BaiQuArenaTask`（白区竞技场卡片计数与周期挑战）、`DemoDrawTask`
   - `OTHERS` 独立收尾工具：`DeliveryTask`（支持多账号轮询送货）、`TakeDeliveryTask`（武陵高价值调度券双模抢单，支持 `7.31万~16.3万` 模板 + OCR 向上取整校验与 `5.6s` 刷新冷却）、`WarehouseTransferTask`、`MatrixCleanOnceTask`、`TestStartGame`
4. **`04 · AUTOMATION`（自动化调度）**
   - `SCHEDULE` Windows 系统计划任务注册与管理（定时无人值守执行 `ok-ef-lite.exe -t DailyTask -e`）、`SCRIPTS` 自定义 JSON 键鼠与视觉导航宏脚本执行器
5. **`05 · LOGS & DIAG`（日志与诊断）**
   - `LOGS` 实时分级着色运行日志、`DIAGNOSIS` 左下角 UID 自动隐私遮罩与 SHA-256 脱敏诊断包导出、`CACHE` 局内战术覆盖层（`OK-EF · UID SHIELD`）开关、`okef.pak` 267 项资产 CRC32 校验与神经网络权重工作集一键释放
6. **`06 · PLUGINS`（插件扩展）**
   - `PLUGINS` JSON 扩展清单零重启热加载与独立启停开关

## 动态分辨率与多 DPI 自适应机制

- **全 16:9 归一化 ROI 与点击投影**：所有检测框、HSV 颜色采样框与点击/拖拽坐标均基于 `[0.0, 1.0]` 归一化比例 (`NormBox`) 实时投影至目标客户区物理像素，天然兼容 `720p`、`900p`、`1080p`、`2K`、`4K` 及任意 16:9 窗口尺寸。
- **多档位优先 + 跨分辨率双线性缩放模板库**：优先按窗口宽度自动路由原生 `_4k` (`>=3800`)、`_2k` (`>=2500`) 或 `1080p` 基准模板；当实际窗口宽度与模板 `ref_w` 不一致时（如 `1600×900` 跑 `1080p` 模板，或 `1080p` 跑仅存在于 `2K/4K` 的武陵委托模板），`TemplateBank` 自动按 `frame.width / ref_w` 双线性重采样并写入 LRU 缓存，同时按比例同步缩放搜索框 `roi_pad`。
- **小地图箭头跨分辨率缩放与二阶段 `0.5°` 旋转匹配**：严格对齐 `2560×1440` 基准中心 `(215/2560, 222/1440)` 与 `(12, 12)` 旋转轴心，采用 **RGB 双线性插值 + Alpha 最近邻插值** 动态缩放 `arrow.png`，通过 `10°` 粗搜（36 向）+ `±10°` 范围内 `0.5°` 步长环绕精搜实现亚度级朝向解算。
- **Per-Monitor V2 DPI 感知**：内置 `PerMonitorV2` 与 `UTF-8` 应用程序清单，UI 控件按显示器 DPI 无损矢量渲染，游戏捕获与后台输入始终锁定真实物理客户区像素。

## 从源码构建与命令行参数

环境要求：Windows 10/11 x64，安装 **Visual Studio 2022**（或 **C++ Build Tools**，含 Windows 10/11 SDK 与 MSVC v143 x64 工具链）。仓库内已附带打包完毕的 `dist/okef.pak` 与 `dist/models/*.oknn`，克隆后无需安装 Python 即可直接编译 C++ 主程序与单元测试套件：

```powershell
# 自动通过 vswhere 定位 MSVC 工具链，编译 ok-ef-lite.exe 并运行原生断言与无头 UI 渲染测试
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1 -Test

# 启动 GUI 战术控制台
.\dist\ok-ef-lite.exe

# 命令行无人值守执行指定任务（完成后自动退出，适合配合系统计划任务）
.\dist\ok-ef-lite.exe -t DailyTask -e

# 命令行执行全链路资产 CRC32 与 AVX2 推理自检
.\dist\ok-ef-lite.exe --self-test
```

如需在本机自定义便携式 MSVC / Python 路径，可在仓库根目录创建已被 `.gitignore` 忽略的 `build.local.ps1`（或设置环境变量 `OKEF_VCVARS` / `OKEF_CVTRES` / `OKEF_PYTHON`）。

## 开源许可与致谢

- 本项目遵循与上游一致的 [**GNU Affero General Public License v3.0 (AGPL-3.0)**](./LICENSE) 开源许可证。
- 业务规则、模板标注与地图网格数据源自上游项目 [`AliceJump/ok-end-field`](https://github.com/AliceJump/ok-end-field)。
