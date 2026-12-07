# OK-EF Lite (`ok-ef-lite`)

`ok-end-field` (`okef`) 的纯原生 **C++20 + Direct2D 1.3 + DirectWrite + AVX2 量化推理** 逐字节省内存省空间重构版。
在 **100% 保留全部业务功能、PP-OCR 逐比特 Q8 精度与 Endfield Tactical UI 视觉设计** 的前提下，彻底裁剪 Python / PySide6 / QtWebEngine / OpenVINO / ONNXRuntime / OpenCV 等 `1,355.5 MiB` 运行时依赖，整套便携发行包（含主程序、全部资产包与三套神经网络模型）总计仅 **`12.94 MiB` (`13,566,598` 字节)**，编译为**零第三方 DLL** 的静态单文件 `ok-ef-lite.exe` (`0.99 MiB`)。

## 核心裁剪与逐字节优化对比

| 维度 | 原版 `okef` (Python + Qt6 + OpenVINO/ORT) | `v0.1.0-baseline` (zlib + 非 OCR Q4) | `v0.2.0-byte-slim` (逐字节省内存省空间版) |
| --- | --- | --- | --- |
| 发行包总大小 | `1,355.50 MiB` (`1,421,372,570` B) | `14.42 MiB` (`15,123,597` B) | **`12.94 MiB` (`13,566,598` B，缩减 99.05%)** |
| 主程序体积 | Python 3.12 + 数百个 DLL/pyd | `1.19 MiB` (`1,249,792` B) | **`0.99 MiB` (`1,038,848` B，零 `<iostream>/<sstream>`，0 个三方 DLL)** |
| 资产与词表包 | 20 张 2K/4K 原始截图 + 散落 JSON/CSV | `2.27 MiB` (`okef.pak` + 独立词表) | **`1.70 MiB` (`1,784,180` B，含词表、Subtract-Green 五向滤波固实 LZMA `solid.oeft` 297 项无损模板与 `OEFL` 网格)** |
| 视觉与神经推理 | OpenVINO (~320 MB) + ONNXRuntime (~145 MB) | `10.96 MiB` (`OKAPNZ01` zlib) | **`10.25 MiB` (`OKAPNL01` 字节平面洗牌 + LZMA1：YOLOv8 Q4 Group-64 `4.19 MiB`，PP-OCR `det`/`rec` Q8 100% 零损 `1.73 MiB` + `4.32 MiB`)** |
| 运行内存占用 | 数百 MiB ~ 1+ GiB 常驻 | GUI 待机 `23.75 MiB` / 自检峰值 `116.95 MiB` | **GUI 待机专用工作集 `17.09 MiB` (-28.0%) / 全链路自检峰值 `67.32 MiB` (-42.4%)** |

## 逐字节省内存与省空间核心架构

1. **零拷贝映射与即用即焚缓存 (`PakArchive` + `OknnModel`)**：`okef.pak` 与 `.oknn` 模型均采用 `CreateFileMappingW` + `MapViewOfFile` 零拷贝读取；启动期一次性 JSON 清单、图标解码、OCR 词表解析完毕后立即调用 `evict_cached` / `evict_all_except("fonts/Saira.ttf")` 归还物理页。
2. **固实像素无损编码 (`OEFT` / `OFS1`)**：297 张预裁剪 COCO 模板先做可逆 `Subtract-Green (G, R-G, B-G, [A])` 色彩去相关与逐行最优 PNG 5 向自适应预测滤波，再合并进单条固实 LZMA1 流 (`templates/solid.oeft`)，彻底消除 297 份独立 PNG 头尾与字典重置开销，像素 100% 逐比特无损 (`ZNCC = 1.0000`)。
3. **无损字节平面洗牌 (`OKAPNL01`)**：利用 IEEE-754 `FP32` / `FP16` 指数高位高度聚集的物理特性，对多字节权重与缩放因子按字节平面转置后再过内置零 DLL 纯 C++20 `lzma1_decompress` 解码器，并在加载时直接原位逆洗牌入张量数组，**PP-OCR `det.oknn` 与 `rec.oknn` Q8 权重解包后 SHA-256 与原始权重逐比特 100% 一致**。
4. **共享工作线程池与 RAII 推理内存瞬时回收**：所有 `OknnModel` 实例共享单一懒加载 `WorkerPool`，每次 `run()` 退出时通过 `RunCleanupGuard` 自动清空 `values`、`f32Scratch`、`im2colBuf` 与各线程 TLS 暂存块并执行 `_heapmin()`；8 张 `.efgrid` 导航地图仅常驻 32 字节头部，规划时采用 4096 格稀疏分页 (`NavPage`，36 KB/页) 替代数千万格全量稠密数组。

## 完整保留的功能矩阵

1. **六大战术工作区与全部子页签**：
   - `01 · SYSTEM` (`CAPTURE` / `GLOBAL` / `ACCOUNTS` / `NOTICE` / `SETTINGS` / `ABOUT`)
   - `02 · DAILY` (`DIJIANG` 帝江号 / `COMBAT` 战斗 / `REWARDS` 奖励 / `OTHERS` 其他 + 520px 右侧滑出战术抽屉 + 250px 小眼睛参数概要弹层)
   - `03 · OPERATIONS` (`WORLD` 5 项大世界实时触发器 / `AUTO` 自动战斗 + 条件轮换 AST 模态编辑器 + 浮动战斗决策监视窗 / `DUNGEON` 核心副本与影拓丰碑、白区竞技场并集 / `OTHERS` 收尾独立任务)
   - `04 · AUTOMATION` (`SCHEDULE` Windows 计划任务 / `SCRIPTS` 自定义脚本宏 / `TEMPLATES` 297 项预裁剪模板预览与 AVX2 ZNCC 实测)
   - `05 · DEVELOPER` (`DIAGNOSIS` SHA-256 脱敏诊断包 / `LOGS` 实时日志 / `DEBUG` 20 项定位与标定单测 / `CODE` 交互式表达式控制台 / `TOOLS` 权重释放与覆盖层工具)
   - `06 · PLUGINS` (`PLUGINS` 扩展清单热导入与开关管理)
2. **多账号与配置体系**：兼容 `configs/*.json` 与 `account_scoped_overrides.json`，支持手机号注册表、单账号任务参数差异覆写、森空岛官方地图 `content` 凭证同步与配置快照导入/导出。
3. **导航与战斗引擎**：自适应分辨率比例尺 (`1706.5 / 画面宽` 与 `1K/2K/4K` 精确档位)、2 阶段旋转 `arrow.png` 朝向检测、8 邻域稀疏分页 A* 网格规划 + 80m/110m 滑索图捷径、战斗五模式 + `RotationAst` 实时条件求值、左下角 UID 自动隐私遮罩与按需懒创建置顶局内战术覆盖层。

## 构建与运行

```powershell
# 一键编译字节洗牌 LZMA 模型、打包固实 okef.pak、构建静态 AVX2 ok-ef-lite.exe 并运行 34 项单元测试
powershell -ExecutionPolicy Bypass -File .\build.ps1 -PackAssets -Test

# 启动 GUI 战术控制台
.\dist\ok-ef-lite.exe

# 命令行定时任务无人值守运行并退出
.\dist\ok-ef-lite.exe -t DailyTask -e

# 无头渲染 UI 视觉快照
.\dist\ok-ef-lite.exe --render-preview .\build\previews
```
