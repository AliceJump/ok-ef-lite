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

## 全量原生功能矩阵（35 项纯用户任务 + 六大战术工作区）

1. **`01 · SYSTEM`（系统与环境）**
   - `CAPTURE` 窗口捕获探测（Windows Graphics Capture D3D11 直捕 / `PrintWindow` 后台渲染 / `BitBlt` 桌面捕获）
   - `GLOBAL` 8 项全局配置（基础选项、战斗排轴、按键映射、动作间隔、地区建设、全局导航网格、视觉与世界定位）
   - `ACCOUNTS` 多账号手机号注册表（支持前 3 后 4 掩码手机号行匹配切号、单账号参数差异覆写、森空岛官方地图 `content` 滑索同步）
   - `NOTICE` SMTP 任务完成通知与脱敏附件、`SETTINGS` 深浅双色战术主题与多语言（简/繁/英/日）实时热切换
2. **`02 · DAILY`（日常一条龙流水线 · 20 项子任务编排）**
   - `DIJIANG` 帝江号：`LiaisonGiftTask`（联络站送礼）、`BoatOrganizeTask`（帝江号自动排班）、`BoatHarvestTask`（帝江号制造与线索收菜）
   - `COMBAT` 战斗日常：`DailyBattleTask`（日常清体力副本与理智药剂策略）、`DemoBattleTask`（干员试用关卡）、`DailyYingTuoTask`（日常影拓丰碑）、`DailyWarEchoTask`（日常战争回响）
   - `REWARDS` 奖励领取：`DailyRewardTask`（日常活跃奖励）、`ActivityRewardTask`（限时活动奖励）
   - `OTHERS` 领地与基建：`MailTask`（邮件收取）、`MatrixCleanTask`（基质自动化清理）、`DeliverySendTask`（运送委托领酬与转交）、`RegionalBuildTask`（据点货组兑换 + 弹性物资好友套利）、`EnvironmentMonitoringPhotoTask`（28 条武陵环境监测路线传送 + 3D 网格导航 + 工具轮盘自动对焦拍照）、`CraftWeaponTask`（武器基质合成）、`CreditCollectTask` / `CreditShopTask`（信用点收取与商店兑换）、`FarmRelatedTask`（畜牧与武陵城农田一键收种）、`DailyDeliveryTask`（日常运送委托）、`HomePointTask`（返回安全锚点）
   - 交互体验：支持 520px 右侧滑出参数抽屉、250px 参数概要悬浮预览窗与 7 分组一条龙启停编排
3. **`03 · OPERATIONS`（业务、副本与大世界触发器）**
   - `WORLD` 大世界实时触发器：`AutoCombatTask`（自动战斗）、`AutoPickTask`（白名单 + 黑名单野外自动拾取）、`AutoInteractionTask`（自动剧情跳过与交互）、`ItemNavigatorTask`（3D 物品罗盘方位/高度差置顶覆盖层 + 按住按键自动标记已收集）
   - `AUTO` 战术战斗调度器：内置伤害基线自动排轴、固定动作序列与 `RotationAst` 实时条件语法树模态编辑器（支持 `4K` 归一技能点槽位采样、连携/终结技高亮检测与 YOLOv8 `battle_end` 结算识别）
   - `DUNGEON` 独立副本：`BattleTask`、`YingTuoTask`、`WarEchoTask`、`BaiQuArenaTask`（白区竞技场卡片计数与周期挑战）、`DemoDrawTask`
   - `OTHERS` 独立收尾工具：`DeliveryTask`（支持多账号轮询送货）、`TakeDeliveryTask`（武陵高价值调度券双模抢单，支持 `7.31万~16.3万` 模板 + OCR 向上取整校验与 `5.6s` 刷新冷却）、`WarehouseTransferTask`、`MatrixCleanOnceTask`、`TestStartGame`
4. **`04 · AUTOMATION`（自动化调度）**
   - `SCHEDULE` Windows 计划任务注册、`SCRIPTS` 自定义键鼠宏、`TEMPLATES` 245 项预裁剪模板可视化检索与实时窗口 ZNCC 匹配置信度测试
5. **`05 · LOGS & DIAG`（日志与诊断）**
   - `LOGS` 实时结构化运行日志、`DIAGNOSIS` 左下角 UID 自动隐私遮罩与 SHA-256 脱敏诊断包导出、`CACHE` 模板缓存与神经网络权重工作集一键释放
6. **`06 · PLUGINS`（插件扩展）**
   - `PLUGINS` JSON 扩展清单热加载与独立启停开关

## 动态分辨率与多 DPI 自适应机制

- **全 16:9 归一化 ROI 与点击投影**：所有检测框、HSV 颜色采样框与点击/拖拽坐标均基于 `[0.0, 1.0]` 归一化比例 (`NormBox`) 实时投影至目标客户区物理像素，天然兼容 `720p`、`900p`、`1080p`、`2K`、`4K` 及任意 16:9 窗口尺寸。
- **多档位优先 + 跨分辨率双线性缩放模板库**：优先按窗口宽度自动路由原生 `_4k` (`>=3800`)、`_2k` (`>=2500`) 或 `1080p` 基准模板；当实际窗口宽度与模板 `ref_w` 不一致时（如 `1600×900` 跑 `1080p` 模板，或 `1080p` 跑仅存在于 `2K/4K` 的武陵委托模板），`TemplateBank` 自动按 `frame.width / ref_w` 双线性重采样并写入 LRU 缓存，同时按比例同步缩放搜索框 `roi_pad`。
- **小地图箭头跨分辨率缩放与二阶段 `0.5°` 旋转匹配**：严格对齐 `2560×1440` 基准中心 `(215/2560, 222/1440)` 与 `(12, 12)` 旋转轴心，采用 **RGB 双线性插值 + Alpha 最近邻插值** 动态缩放 `arrow.png`，通过 `10°` 粗搜（36 向）+ `±10°` 范围内 `0.5°` 步长环绕精搜实现亚度级朝向解算。
- **Per-Monitor V2 DPI 感知**：内置 `PerMonitorV2` 与 `UTF-8` 应用程序清单，UI 控件按显示器 DPI 无损矢量渲染，游戏捕获与后台输入始终锁定真实物理客户区像素。

## 从源码构建与命令行参数

环境要求：Windows 10/11 x64，安装 **Visual Studio 2022**（或 **C++ Build Tools**，含 Windows 10/11 SDK 与 MSVC v143 x64 工具链）。仓库内已附带打包完毕的 `dist/okef.pak` 与 `dist/models/*.oknn`，克隆后无需安装 Python 即可直接编译 C++ 主程序与单元测试套件：

```powershell
# 自动通过 vswhere 定位 MSVC 工具链，编译 ok-ef-lite.exe 并运行 157 项原生断言与无头 UI 渲染测试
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
