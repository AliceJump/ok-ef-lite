# OK-EF Lite 界面架构与动态交互图鉴 (`Endfield Tactical UI`)

本文档完整展示 `ok-ef-lite` 纯原生 **C++20 + Win32 + Direct2D 1.3 + DirectWrite** 战术控制台的界面布局、色彩与字体规范、动态交互机制以及六大工作区实机渲染图。所有动图与截图均由真实编译产物 `dist/ok-ef-lite.exe`（`1.25 MiB` 零三方 DLL 单文件）通过 [`tools/record_demo.py`](../tools/record_demo.py) 实时驱动渲染生成。

![OK-EF Lite 全景动态交互总览](gifs/hero-overview-tour.gif)

## 1. 视觉系统与原生渲染管线

在彻底剥离 PySide6 / Qt6 / QtWebEngine 约 `240+ MiB` GUI 运行时的前提下，`ok-ef-lite` 基于系统内置 `d2d1.dll`、`dwrite.dll`、`dwmapi.dll` 与 `windowscodecs.dll` 1:1 还原了 **Endfield Tactical UI** 工业战术视觉体系：

- **标志性三色顶栏条 (`TRI_STRIP`) 与无边框 DWM 窗口**：窗口顶部 3px 全宽绘制 `#FF00F0` / `#FFFA00` / `#00FFA2` 三段识别条；通过 `WM_NCCALCSIZE`、`WM_NCHITTEST` 与 `DwmExtendFrameIntoClientArea` 在无系统标准标题栏的前提下完整保留 Windows 11 原生阴影、贴靠布局（Aero Snap）、双显示器 `WM_DPICHANGED` 无损缩放与右上角准心一键复位（`1440×900` DIPs）。
- **零临时文件内存字体加载**：内置于 `okef.pak` 的 `fonts/Saira.ttf` 通过 `IDWriteFactory5::CreateInMemoryFontFileLoader` 直接从内存映射视图构建 `IDWriteFontCollection1`，搭配系统 `Microsoft YaHei UI` 与 `Consolas`，在零磁盘释放、零 GDI 副本拷贝的前提下实现高 DPI 几何抗锯齿排版。
- **切角几何图元与等高线暗纹**：所有导航项、分段标签栏、操作按钮、编号墨水签（`01`~`20`）与双格策略标签（`键 | 值`）均采用右下 `45°` 矢量斜切路径几何（`ID2D1PathGeometry`）；工作区底板叠加双锚点贝塞尔地形等高线（`paint_contours`）与 `-45°` 工业斜纹带（`draw_hatch_band`）。

| 语义角色 | 深色战术主题 (`Dark`, 默认) | 浅色战术主题 (`Light`) | 用途说明 |
| --- | --- | --- | --- |
| `canvas` / `panel` | `#2D2D2B` / `#373735` | `#F4F4F2` / `#FFFFFF` | 主工作区底板与卡片/抽屉面板承载层 |
| `text` / `muted` | `#ECECEB` / `#B6B6B5` | `#161616` / `#5C5C5C` | 主标题正文与眉标/辅助说明文字 |
| `signal` / `on_signal` | `#FFFA00` / `#161616` | `#FFFA00` / `#161616` | 信号黄激活态、按钮擦除填充、当前分段与强提示 Toast |
| `online` / `danger` | `#00FFA2` / `#FF8A7A` | `#00FFA2` / `#B3261E` | 16:9 游戏窗口在线锁定状态灯 / 危险开关与错误日志高亮 |

## 2. 核心动态交互机制

### 2.1 `280ms` 信号黄贝塞尔擦除按钮 · `256px` 悬浮参数树 · `520px` 右侧滑出战术抽屉

![日常一条龙流水线与战术参数抽屉交互](gifs/daily-pipeline-drawer.gif)

- **`280ms` 双层裁剪擦除动效 (`EndfieldActionButton`)**：鼠标悬停至任意战术按钮时，以 `60 FPS` 帧率按 `cubic-bezier(0.7, 0.0, 0.2, 1.0)` 曲线自左向右推进裁剪分割线 `split_x`。按钮底色与文字前景色在擦除边界两侧通过双 `ID2D1Layer` / 轴对齐裁剪区同步反转（幽灵按钮擦除为 `#FFFA00` 信号黄底 + `#161616` 深墨字，主信号黄按钮反向擦除为高对比强调色），移出时平滑回退。
- **`[👁]` 零点击悬浮参数概览树 (`ParamPreviewPopup`)**：将光标悬停于任务卡片右侧的切角眼睛图标，无需打开抽屉即可在锚点旁即时浮出 `256px` 信号黄描边概览卡，按分组与条件规则（`↳` 缩进树）列出该任务当前生效的关键参数。
- **`520px` 右侧滑出式参数抽屉 (`EndfieldTacticalDrawer`)**：点击「`调整参数`」、「`一条龙设置`」或账号行的「`覆写一条龙参数`」时，右侧滑出 `520px` 独立滚动表单抽屉，左侧覆盖半透明遮罩（支持点击遮罩或按 `ESC` 键瞬时收起）。表单内原生支持切角下拉框 `▾`、数值步进器 `-` / `+`、内联文本编辑弹窗、开关滑块与底部「`恢复默认` / `立即单测运行` / `保存并同步`」三联操作栏，落盘后底部弹出信号黄切角 Toast 横幅。

### 2.2 实时条件轮换 `AST` 模态编辑器与浮动战斗决策监视窗

![实时条件轮换 AST 编辑器与浮动战斗决策窗口](gifs/combat-ast-and-hud.gif)

- **条件轮换语法树模态构建器 (`RotationAstModal`)**：在 `03 · OPERATIONS → AUTO · 自动战斗` 中点击「`编辑条件轮换 AST`」，弹出 `680×530` DIPs 独立 Direct2D 模态窗口。支持可视化切换逻辑组合（`单条件 ATOM` / `全部满足 ALL` / `任一满足 ANY` / `取反 NOT`）、10 种战场实时采样条件原子（`link`、`ult1~4`、`skill>=1.0~3.0`）与 11 类触发动作（`e`、`1~4`、`ult_1~4`、`normal_1.0`、`sleep_0.5`），支持插入直接动作或 `IF` 条件块、单条规则独立开关、上下顺序调整与保存自动归一化校验（`RotationAst::normalize`）。
- **置顶实时战斗决策窗口 (`CombatDecisionWindow`)**：点击顶栏「`战斗决策窗`」或战斗页「`打开决策窗口`」呼出 `380×330` DIPs 无边框置顶 HUD，实时可视化三段式技能点槽位（`SKILL GAUGE · 0.00 ~ 3.00`）、四名干员终结技就绪牌（`ULT#1~4`）、连携技状态（`LINK READY` / `LINK WAIT`）、当前命中动作原因及历史决策时间线。
- **局内隐私与识别覆盖层 (`InGameOverlayWindow`)**：开启「显示局内战术覆盖层」并锁定游戏窗口后，自动挂载透明鼠标穿透分层窗口（`WS_EX_TRANSPARENT | WS_EX_LAYERED`），在左下角绘制 `OK-EF · UID SHIELD` 物理遮罩并实时叠加黄色目标检测框与小地图朝向矢量。

### 2.3 免重启深浅主题热切 · 顶栏连接胶囊菜单 · 侧栏响应式折叠

![主题热切、顶栏连接弹出菜单与侧栏折叠交互](gifs/theme-responsive-popover.gif)

- **顶栏连接胶囊与快照菜单 (`ConnectionPopover`)**：顶栏左侧胶囊实时轮询 `Endfield.exe (UnityWndClass)` 客户区分辨率与 16:9 比例状态；点击展开信号黄描边快捷菜单，一键执行「`上传 / 导出脱敏日志包`」、「`导出全部配置快照` (`okef_configs_backup.json`)」与「`导入外部配置快照`」。
- **深浅双色战术主题零重启切换**：点击顶栏 `☀ LIGHT` / `☾ DARK`（或在基础设置中修改），主窗口、DWM 沉浸式标题框与浮动战斗决策窗同步切换至浅色/深色战术调色板并自动持久化。
- **手动与 `< 1008px` 自动紧凑侧栏 (`212px ↔ 48px`)**：点击左下角「`« 收起侧栏`」或将窗口宽度缩窄至 `1008px` DIPs 以下时，左侧导航栏自动折叠为 `48px` 纯数字战术窄轨（`01`~`06`），释放全部横向空间给任务矩阵与参数抽屉。

## 3. 六大战术工作区实机图鉴 (`1440×900`)

### `01 · SYSTEM` — 系统探测、全局配置与多账号注册表

| `CAPTURE · 截图方式`（16:9 窗口锁定与自适应小地图比例尺） | `ACCOUNTS · 账号配置`（掩码手机号多账号、地图凭证与单账号任务覆写） |
| --- | --- |
| ![01 SYSTEM CAPTURE](screenshots/ws01-system-capture.png) | ![01 SYSTEM ACCOUNTS](screenshots/ws01-system-accounts.png) |

### `02 · DAILY` & `03 · OPERATIONS` — 日常一条龙矩阵与大世界触发器（深/浅双主题对比）

| `02 · DAILY`（日常检查点卡片、双格策略标签与分组一键启停） | `03 · OPERATIONS`（浅色战术主题 `#F4F4F2` 下的大世界实时触发器） |
| --- | --- |
| ![02 DAILY MATRIX DARK](screenshots/ws02-daily-matrix-dark.png) | ![03 OPERATIONS LIGHT](screenshots/ws03-operations-light.png) |

### `04 · AUTOMATION`、`05 · LOGS & DIAG` & `06 · PLUGINS` — 自动化宏、脱敏诊断与热插拔扩展

| `04 · AUTOMATION`（计划任务与自定义键鼠/导航脚本） | `05 · LOGS & DIAG`（`okef.pak` CRC32 校验与 SHA-256 脱敏诊断导出） | `06 · PLUGINS`（JSON 扩展清单零重启挂载与独立开关） |
| --- | --- | --- |
| ![04 AUTOMATION](screenshots/ws04-automation-scripts.png) | ![05 LOGS AND DIAG](screenshots/ws05-logs-diagnostics.png) | ![06 PLUGINS](screenshots/ws06-plugins.png) |

## 4. 本地复现与重新生成文档媒体

仓库内置自动化实机渲染与录制脚本 [`tools/record_demo.py`](../tools/record_demo.py)（需要本机 `PATH` 中存在 `ffmpeg` 且 Python 环境含 `numpy`、`Pillow`）。脚本会在隔离临时目录 `build/demo_stage/` 中启动 `dist/ok-ef-lite.exe` 与 `1920×1080` 测试目标窗口，不会修改 `dist/` 下的任何现有用户配置：

```powershell
# 一键生成全部 7 张高清工作区截图与 4 组动态交互 GIF
python .\tools\record_demo.py

# 按需单独渲染指定条目
python .\tools\record_demo.py --only shots
python .\tools\record_demo.py --only combat-ast-and-hud
```
