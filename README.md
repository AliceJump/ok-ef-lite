# OK-EF Lite (`ok-ef-lite`)

`ok-end-field` (`okef`) 的纯原生 **C++20 + Direct2D 1.3 + DirectWrite + AVX2 量化推理** 轻量级重构版。
在 **100% 保留全部业务功能与 Endfield Tactical UI 视觉设计** 的前提下，彻底裁剪 Python / PySide6 / QtWebEngine / OpenVINO / ONNXRuntime / OpenCV 等超 1.15 GB 的冗余运行时依赖，编译为**零三方 DLL** 的静态单文件 `ok-ef-lite.exe`。

## 核心裁剪与性能对比

| 维度 | 原版 `okef` (Python + Qt6 + OpenVINO/ORT) | `ok-ef-lite` (Native C++20 + AVX2 `.oknn`) |
| --- | --- | --- |
| 主程序与运行时体积 | ~1,150 MB (`python312` + `PySide6` + `QtWebEngine` + `OpenVINO` + `ORT` + `OpenCV`) | **`< 600 KB` 单可执行文件 (`ok-ef-lite.exe`)，0 个第三方 DLL** |
| 模板与配置资产 | 20 张完整 2K/4K 原始截图 + 散落 JSON/CSV/Python 模块 | **`okef.pak` (~3.0 MB)**，`MapViewOfFile` `< 100 µs` 零拷贝挂载，仅预裁剪 297 个 COCO 标注框 + 内嵌 `Saira.ttf` |
| 视觉与神经推理 | OpenVINO 2026 (~320 MB) 跑 36.2 MB FP32 `best.onnx` + ONNXRuntime (~145 MB) 跑 PP-OCR | **纯 C++20 多线程 AVX2+FMA Q8 量化引擎 (`OknnModel`)**：`battle_end.oknn` (`9.29 MB`) + `det.oknn`/`rec.oknn` (`7.86 MB`)，按需懒加载 + 空闲自动卸载 |
| UI 框架与设计 | PySide6 + QFluentWidgets + 29 个运行时 Monkey-Patch + QtWebEngine | **原生 Direct2D 1.3 + DirectWrite 内存字体加载器 (`Saira.ttf`)**，1:1 还原 `TriStrip`、280ms 信号黄擦除按钮、地形等高线、斜纹带、战术滑出抽屉与悬停小眼睛弹层 |

## 完整保留的功能矩阵

1. **六大战术工作区与全部子页签**：
   - `01 · SYSTEM` (`CAPTURE` / `GLOBAL` / `ACCOUNTS` / `NOTICE` / `SETTINGS` / `ABOUT`)
   - `02 · DAILY` (`DIJIANG` 帝江号 / `COMBAT` 战斗 / `REWARDS` 奖励 / `OTHERS` 其他 + 520px 右侧滑出战术抽屉 + 250px 小眼睛参数概要弹层)
   - `03 · OPERATIONS` (`WORLD` 5 项大世界实时触发器 / `AUTO` 自动战斗 + 条件轮换 AST 模态编辑器 + 浮动战斗决策监视窗 / `DUNGEON` 核心副本与影拓丰碑、百区竞技场并集 / `OTHERS` 收尾独立任务)
   - `04 · AUTOMATION` (`SCHEDULE` Windows 计划任务 / `SCRIPTS` 自定义脚本宏 / `TEMPLATES` 297 项预裁剪模板预览与 AVX2 ZNCC 实测)
   - `05 · DEVELOPER` (`DIAGNOSIS` SHA-256 脱敏诊断包 / `LOGS` 实时日志 / `DEBUG` 20 项定位与标定单测 / `CODE` 交互式表达式控制台 / `TOOLS` 权重释放与覆盖层工具)
   - `06 · PLUGINS` (`PLUGINS` 扩展清单热导入与开关管理)
2. **多账号与配置体系**：兼容 `configs/*.json` 与 `account_scoped_overrides.json`，支持手机号注册表、单账号任务参数差异覆写、森空岛官方地图 `content` 凭证同步与配置快照导入/导出。
3. **导航与战斗引擎**：自适应分辨率比例尺 (`1706.5 / 画面宽` 与 `1K/2K/4K` 精确档位)、2 阶段旋转 `arrow.png` 朝向检测、8 邻域 A* 网格规划 + 80m/110m 滑索图捷径、战斗五模式 + `RotationAst` 实时条件求值、左下角 UID 自动隐私遮罩与置顶穿透局内战术覆盖层。

## 构建与运行

```powershell
# 一键编译 Q8 模型、打包 okef.pak、构建静态 AVX2 ok-ef-lite.exe 并运行全套单元测试
powershell -ExecutionPolicy Bypass -File .\build.ps1 -PackAssets -Test

# 启动 GUI 战术控制台
.\dist\ok-ef-lite.exe

# 命令行定时任务无人值守运行并退出
.\dist\ok-ef-lite.exe -t DailyTask -e

# 无头渲染 UI 视觉快照
.\dist\ok-ef-lite.exe --render-preview .\build\previews
```
