# Victoria 3 性能加速插件 `v0.2.0`（`1.15.3 x64`）

[English](README.md) | **简体中文**

[![构建与测试](https://img.shields.io/badge/构建与测试-离线通过-brightgreen)]()
[![Victoria 3 版本](https://img.shields.io/badge/Victoria%203-Steam%201.15.3%20x64-blue)](#安装与使用)
[![计算语义](https://img.shields.io/badge/计算语义-排序稳定-orange)](#正确性与安全性验证)
[![开源协议](https://img.shields.io/badge/License-MIT-yellow)](LICENSE)

面向 **Victoria 3 `1.15.3`（Windows x64 / Steam）** 的原生 C++20 性能优化插件。

本项目沿用 HOI4、EU4 与 Stellaris 性能加速器的原生运行时方向，但当前已验证的范围更窄。它重点处理经过实测确认的引擎排序边界、启动期重复文件查询、目录枚举、任务线程放置、执行速度节流以及已校验的 zlib 压缩边界，不把尚未实测的结果写成游戏提速倍数。

实现遵守以下约束：

- 不修改任何游戏本体或 Mod 的 `.txt` 脚本文件。
- 不跳过模拟 tick，也不削减 AI 逻辑。
- 不改变存档格式、联机校验码或游戏规则。
- 每个引擎 Hook 都必须先通过已知构建检查和函数体校验。
- 输入形态或目标函数超出已验证契约时，调用原版引擎函数。
- AI 优化器只生成独立 Mod，不属于运行时插件。

---

## 运行时配置（`v0.2.0`）

发行配置默认开启全部独立性能路径，并开启会带来少量热路径开销的计数与计时。CPU 线程上限仍按实际拓扑推导，不写死数字。

| 子系统 | 当前路径 | 验证证据 | 游戏速度状态 |
|---|---|---|---|
| 模拟计算 | 至少 512 个连续指针使用三趟 11 位 LSD 稳定基数排序 | 最多 16,384 个元素的差分测试、原生 Hook 和目标范围校验 | 仅有离线对比结果 |
| 模拟任务 | 记录 7 个已校验 1.15.3 任务函数耗时 | 函数范围锁定、`.pdata` 边界、自动调用目标检查 | 诊断功能，不宣称提速 |
| CPU 放置 | P/E 任务类别、主线程 P 核预留、普通线程提权、单通道硬亲和 | 拓扑测试、代理宿主注入、调度器计数 | 待实机 A/B |
| Windows 执行状态 | 关闭进程与任务线程执行速度节流 | 代理宿主遥测 | 待实机 A/B |
| 启动 I/O | 属性缓存、目录 miss 缓存、目录回放、顺序读取和大批量枚举提示 | 缓存正确性、枚举回放、API 转发测试 | 启动阶段优化 |
| 压缩 | 已校验 level-1 deflate 与兼容 inflate 流交给 zlib-ng | 与 zlib 1.2.11 的明文和 Adler-32 对照，本机存档往返 | 待实机存读档 A/B |
| 临界区交接 | 新临界区使用 8192 次有界用户态自旋 | Hook 与代理宿主计数 | 待实机 A/B |
| 遥测 | 排序、启动 I/O、临界区和线程让出计数在线程本地累计后批量合并 | 多线程聚合测试 | 降低热路径竞争 |

上表用来区分离线证据、诊断功能和待验证收益。项目不会把微基准换算成游戏提速倍数；只有同存档、同速度、同 Mod 列表、同硬件下的匹配 TickTask 导出，才会作为模拟对照依据。

---

## 全部优化清单（`v0.2.0`）

### 一、模拟计算与任务计时

1. **稳定指针排序替换**
   - **Victoria 3 原版局限**：原生指针排序使用 32 元素插入排序和归并路径。大型政治、经济与 AI 容器在模拟期间会反复排序同一批指针。
   - **改进**：对 RVA `0x1079DC0` 的已验证排序函数安装替换，使用稳定 LSD 基数排序。键预扫描按相邻元素链式推进，全部键相同时直接返回；数组只处理实际变化的 11 位段，最后一趟不再搬移后续无人读取的键。完整三趟排序复用第三指针缓冲直接落到最终位置，省掉最后一次整段复制。64 MiB 工作区预算包含指针缓冲、键缓冲和段偏移表。少于 512 个元素、输入不连续、目标前缀校验失败或超过工作区预算时，全部调用原版排序器。
   - **验证**：与 `std::stable_sort` 做差分，覆盖大量重复键、低位键、随机 32 位键和引擎块状数据。离线交叉点是 512 个元素，256 个元素及以下继续使用原版路径。

2. **7 个模拟任务耗时**
   - **Victoria 3 原版局限**：TickTask 导出按大任务归类，无法判断内部替换是否改变具体模拟函数。
   - **改进**：为 `RecalculateModifierNodes`、`UpdatePopGrowth`、`UpdateEmployment`、`ProcessEconomicMigration`、`UpdateWorldMarket`、`PrepareNavyAIData` 和 `UpdateAI` 安装计时 Hook。
   - **安全边界**：每个目标都校验 PE 时间戳、映像大小、校验和与 `.pdata` 范围。构建不匹配时，全部计时 Hook 保持关闭。
   - **输出**：`plugins\vic3_compute_timings.csv` 记录调用次数、累计纳秒和最长单次调用。

3. **TickTask 诊断工具**
   - **Victoria 3 原版局限**：任务耗时、gamestate 持有时长、帧周期和同帧冲突对只以平面 CSV 导出，没有统一视图。
   - **改进**：`tools\ticktask_report.py` 支持热点排序、帧分位、同帧冲突、基线对照、自动阈值和插件任务计时。
   - **统计口径**：`lock_ms` 是每个任务单次最长 gamestate 持锁时间，不是等待时间。每帧任务调用次数不一致时，工具拒绝对比。

### 二、任务放置与执行状态

4. **混合 P/E 核任务分类**
   - **Victoria 3 原版局限**：引擎任务线程在突发模拟负载中可能跨大小核迁移。低优先级工作与延迟敏感工作共享核心，会让超量线程的成本被隐藏。
   - **改进**：拆分普通任务与低优先级任务预算，分别放入 P 核和 E 核类别；首个 P 核通道留给模拟主线程；发现线程数量受实际逻辑拓扑限制。
   - **默认范围**：普通线程进入 P 核类别，后台线程进入 E 核类别。`compact_task_groups_per_core` 保持 `0`，因为把多个普通线程压到同一物理 P 核可能降低总吞吐。

5. **单通道硬亲和与普通线程提权**
   - **Victoria 3 原版局限**：核心类别掩码仍允许 Windows 在 SMT 兄弟和物理核之间迁移线程，长模拟突发会带来缓存迁移。
   - **改进**：任务线程完成命名分类后固定到一条逻辑处理器，普通任务线程提升到 above-normal 优先级。对照测试时可分别关闭 `hard_affinity` 和 `normal_thread_above_normal`。
   - **安全边界**：只有 Victoria 3 按已识别的任务命名模式创建线程后，放置逻辑才会执行。

6. **执行速度节流与定时器**
   - **Victoria 3 原版局限**：Windows 可能在长时间后台任务中降低原生线程的执行速度。
   - **改进**：关闭进程级执行速度节流，并对每个命名任务线程单独关闭节流；请求 1 ms 系统定时器精度；新初始化的引擎临界区获得有界用户态自旋。
   - **默认范围**：模拟主线程的放置和优先级仍交给 Windows。需要受控对比时可显式开启主线程绑定。

### 三、启动加载与只读 I/O

7. **只读文件属性缓存**
   - **Victoria 3 原版局限**：启动阶段重复探测同一条游戏、用户和创意工坊路径的 `GetFileAttributesExW` 与 `GetFileAttributesA`。
   - **改进**：只缓存批准根目录内的成功与失败元数据，并受 TTL 和条目上限约束。ANSI API 只有在路径能无损转成 Unicode 时才复用缓存。

8. **目录 miss 与完整列表缓存**
   - **Victoria 3 原版局限**：Mod 加载会重复执行失败的目录探测和完整 `FindFirstFile` 遍历。
   - **改进**：失败探测不保留任何活动句柄。完整只读枚举只保存紧凑元数据和 `MAX_PATH` 文件名，重复扫描直接回放，不再为每条记录保留两份 `WIN32_FIND_DATAW`。目录键使用与相等判断一致的大小写折叠哈希，不同大小写的同一路径会命中同一缓存项。过期记录在相同 key 过期或缓存达到预算时回收。

9. **顺序读取与大目录批量枚举提示**
   - **Victoria 3 原版局限**：只读启动文件没有访问模式提示，基础目录枚举按较小批次取回。
   - **改进**：给符合条件的只读文件添加 `FILE_FLAG_SEQUENTIAL_SCAN`，给基础目录查询添加 `FIND_FIRST_EX_LARGE_FETCH`。
   - **作用窗口**：默认只在启动后 180 秒内生效。窗口结束后，加载 Hook 全部直通原 API。

### 四、压缩桥与原生安全

10. **zlib-ng 压缩桥**
    - **Victoria 3 原版局限**：游戏使用静态 zlib 1.2.11 处理压缩流与存档负载。
    - **改进**：通过唯一 `.pdata` 边界定位 8 个 zlib 函数，把已验证的 level-1 deflate 流和兼容 inflate 流交给 zlib-ng 2.3.3。同一线程连续处理同一条流时直接复用线程本地适配器，不再重复竞争全局流表互斥锁；reset 与 end 仍同步更新共享表。其他压缩等级继续调用原版。
    - **验证**：zlib-ng 输出必须能被原始 zlib 1.2.11 解码，明文和 Adler-32 必须一致。level-1 流经过 `deflateReset` 后仍复用本机适配器。本机存在 Victoria 3 `gamestate` 时，测试会执行完整往返。

11. **失败关闭的 `version.dll` 代理**
    - **实现**：完整转发系统 `version.dll` 的 17 个导出，只在名为 `victoria3.exe` 的宿主中加载加速插件。
    - **校验**：机器类型、映像、函数前缀或 `.pdata` 范围不匹配时，不启用 Hook。

12. **只读范围守卫**
    - **实现**：VFS Hook 只处理游戏、用户数据、宿主、创意工坊和显式配置的根目录。
    - **安全**：不保留成功枚举句柄；缓存命中只接受只读请求；插件不写入游戏或 Mod 的 `.txt` 文件。

---

## 安装与使用

### 环境要求

- **Victoria 3 Steam `1.15.3`（Windows x64）**
- Windows 10 或 Windows 11 x64
- 从源码构建时需要 Visual Studio 2022 与 MSVC x64 工具链

当前引擎 Hook 校验以下宿主信息：

```text
image_size = 0x612F000
timestamp  = 0x6B0D428D
checksum   = 0x05FCB40A
```

Victoria 3 更新后代理仍可加载，但在新版完成独立验证前，内部 Hook 保持关闭。

### 部署步骤

1. 完全退出 Victoria 3。
2. 从 [GitHub Releases](https://github.com/cyberlieflife/Victoria3-Perf-Accelerator/releases) 下载 `Victoria3-Perf-Accelerator-v0.2.0-win64.zip`。
3. 打开游戏的 `binaries` 目录：

   ```text
   D:\Steam\steamapps\common\Victoria 3\binaries
   ```

4. 如果目录已有 `version.dll`，先备份原文件。
5. 解压后应形成以下结构：

   ```text
   Victoria 3/
   └── binaries/
       ├── victoria3.exe
       ├── version.dll
       └── plugins/
           ├── vic3_perf_accel.dll
           └── vic3_perf_accel.ini
   ```

6. 正常启动 Victoria 3。
7. 打开 `binaries\plugins\vic3_perf_accel.log`。加载成功时最后一行是：

   ```text
   [READY] Victoria 3 Perf Accelerator active
   ```

如果已有第三方加载器占用 `version.dll`，保留原加载器，只复制 `plugins` 目录。原加载器必须转发系统 `version.dll` 的常规导出。

### 卸载

1. 退出 Victoria 3。
2. 删除 `binaries\plugins\vic3_perf_accel.dll`。
3. 恢复备份的 `version.dll`。
4. 不再使用时，可以删除 `vic3_perf_accel.ini` 和插件目录。

---

## 配置

配置文件是 `plugins\vic3_perf_accel.ini`，保存为 UTF-8 无 BOM。发行配置默认开启所有性能路径。

完整旁路插件：

```ini
[general]
enabled = 0
```

### 进程

```ini
[process]
timer_resolution = 1
power_throttling = 1
steer_worker_threads = 1
core_class_affinity = 1
hard_affinity = 1
normal_thread_above_normal = 1
tune_task_execution = 1
lower_background_priority = 1
critical_section_spin_count = 8192
```

`worker_thread_cap = 0` 按 CPU 拓扑推导线程预算，`normal_task_threads = 0` 与 `low_priority_task_threads = 0` 分别为两类任务推导预算。`compact_task_groups_per_core = 0` 让线程分散到物理 P 核。`main_thread_p_core = 0` 与 `main_thread_above_normal = 0` 让 Windows 管理模拟主线程。

需要关闭任务放置层做对照时，可以一起修改：

```ini
steer_worker_threads = 0
core_class_affinity = 0
hard_affinity = 0
normal_thread_above_normal = 0
tune_task_execution = 0
```

### 加载

```ini
[loading]
file_attribute_cache = 1
startup_window_sec = 180
cache_ttl_ms = 5000
max_cache_entries = 100000
sequential_read_hint = 1
directory_miss_cache = 1
directory_listing_cache = 1
max_directory_entries_per_listing = 8192
max_cached_directory_entries = 32768
large_fetch_hint = 1
extra_root_1 =
extra_root_2 =
```

`extra_root_1` 与 `extra_root_2` 各接受一个显式只读 Mod 根目录。失败探测缓存与成功元数据使用相同的批准根目录检查。

### 压缩

```ini
[compression]
observe = 1
canary = 1
canary_level = 1
bridge_deflate = 1
bridge_inflate = 1
```

`observe` 记录压缩桥活动，`canary` 对已验证流启用替换。`bridge_deflate` 与 `bridge_inflate` 可以单独关闭一个方向。

### 模拟

```ini
[simulation]
compute_timing = 1
stable_sort = 1
stable_sort_telemetry = 1
```

`stable_sort = 0` 保留原版排序器。`compute_timing` 与 `stable_sort_telemetry` 会记录测量数据；排序计数先在线程本地累计，再批量合并。

### 遥测

```ini
[telemetry]
sync_counters = 1
```

`sync_counters` 统计临界区进入、线程让出和启动 I/O 计数。这些计数先在线程本地累计，再批量合并。

---

## 从源码构建

需要：

- Windows x64
- Visual Studio 2022，安装 **使用 C++ 的桌面开发** 工作负载

在仓库根目录运行：

```bat
build.bat
```

脚本会构建代理、插件、探针、测试宿主和测试程序，并自动运行离线验证。产物位于：

```text
dist\version.dll
dist\plugins\vic3_perf_accel.dll
dist\plugins\vic3_perf_accel.ini
dist\vic3_probe.exe
dist\vic3_perf_tests.exe
```

生成发布压缩包：

```bat
D:\Python313\python.exe tools\package_release.py
```

压缩包输出到 `dist\Victoria3-Perf-Accelerator-v0.2.0-win64.zip`。

---

## 正确性与安全性验证

### 离线二进制与运行时门禁

```bat
dist\vic3_probe.exe --exe "D:\Steam\steamapps\common\Victoria 3\binaries\victoria3.exe" --game-root "D:\Steam\steamapps\common\Victoria 3" --simulation
dist\vic3_probe.exe --exe "D:\Steam\steamapps\common\Victoria 3\binaries\victoria3.exe" --game-root "D:\Steam\steamapps\common\Victoria 3" --zlib
D:\Python313\python.exe tools\verify_vic3_perf.py
```

本机测试覆盖：

- 完整 17 个 `version.dll` 代理导出；
- PE 信息、`.pdata` 范围、相对调用目标和特征串扫描；
- 7 个模拟任务的函数目标范围；
- 计时开启、关闭及跨线程切换时的任务转发；
- 基数排序等价性、稳定性、段选择和工作区上限；
- 启动元数据、失败探测、目录列表与枚举回放；
- zlib-ng 明文和 Adler-32 一致性；
- 代理宿主注入与遥测导出。

### 模拟对照

没有受控 OFF/ON 证据时，项目不公布模拟提速百分比。对照必须使用同一存档、同一速度、同一 Mod 列表和同一硬件：

1. 使用 `[general] enabled = 0` 推进固定月份数。
2. 导出 `ticktask_timings.csv`。
3. 使用发行配置推进同一存档相同月份数。
4. 导出第二份 `ticktask_timings.csv`。
5. 对比两份匹配样本：

   ```bat
   D:\Python313\python.exe tools\ticktask_report.py baseline.csv --compare candidate.csv --frames --hotspots
   ```

每帧任务调用次数不一致时，工具拒绝对比。`lock_ms` 是每个任务单次最长 gamestate 持锁时间之和，不是等待时间。

查看插件 7 个任务计时：

```bat
D:\Python313\python.exe tools\ticktask_report.py ticktask_timings.csv --compute-dump plugins\vic3_compute_timings.csv
```

### 现有测量

| 测量项 | 范围或数据 | 结果 | 用途 |
|---|---|---:|---|
| 重复键基数排序交叉点 | 512 至 16,384 个指针 | 离线基准中 512 个以上更快 | 支持生产阈值 |
| 随机 32 位键排序交叉点 | 512 至 16,384 个指针 | 离线基准中 512 个以上更快 | 支持生产阈值 |
| 三缓冲随机 32 位排序 | 16,384 个指针 | 多次本机运行更快，且不再复制整个数组 | 支撑完整三趟路径 |
| 引擎块状排序 | 32 至 512 个指针 | 512 个以下保留原版路径 | 记录回落边界 |
| 重复数据 level-1 压缩 | 仓库测试数据 | 多次本机运行更快，具体速率随运行波动 | 仅压缩子系统证据 |
| 混合数据 level-1 压缩 | 仓库测试数据 | 多次本机运行更快，具体速率随运行波动 | 仅压缩子系统证据 |
| 实机模拟 | 尚未记录 | 不宣称提速 | 需要同存档 A/B |

这些数字只证明子系统行为，不代表游戏模拟提速。

---

## 常见问题

| 现象 | 处理 |
|---|---|
| 没有 `vic3_perf_accel.log` | 确认 `version.dll` 与 `plugins` 位于 `binaries` 目录。 |
| 日志提示 `host is not victoria3.exe` | 从其他可执行文件移除代理，只安装到 Victoria 3。 |
| 内部 Hook 未启用 | 检查 PE 信息与已验证构建。未知构建会失败关闭。 |
| 没有 `vfs root=` 日志 | 检查启动窗口配置与批准根目录。 |
| 日志显示 `simulation sort=0` | 检查游戏版本和目标函数前缀。原版排序器会继续工作。 |
| 找不到 `ticktask_timings.csv` | 先启用 Victoria 3 的 TickTask 计时导出。插件无法生成缺失的游戏导出。 |
| 压缩桥没有解析成功 | 检查 `compression mode=... resolved=... installed=...` 日志。 |
| 游戏更新后内部功能失效 | 可以保留启动 I/O 代理，或移除插件等待新版验证。 |

---

## 兼容性与协议

当前引擎契约只对 Victoria 3 `1.15.3` Windows x64 验证。`tools\build_ai_trial.py` 生成的 AI 脚本优化器位于独立 Mod 目录，运行时插件不会自动安装。

本项目使用 [MIT License](LICENSE)。随项目分发的第三方组件保留各自协议：MinHook 使用 BSD 2-Clause，zlib 1.2.11 与 zlib-ng 使用 zlib License。
