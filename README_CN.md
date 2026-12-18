# Victoria 3 Perf Accelerator

面向 Victoria 3 的 Windows x64 原生性能加速器。当前版本 `0.2.0`，基于 Victoria 3 1.15.x，
游戏本体与存档保持只读；内部计算优化通过独立 Mod 分发。

## 当前功能

- `version.dll` 透明代理仅在 `victoria3.exe` 中加载 `plugins\vic3_perf_accel.dll`，
  同时完整转发系统 `version.dll` 的 17 个导出接口。
- 插件启动前校验宿主进程名称与 AMD64 PE 映像，任一检查失败即保持关闭。
- 启动期缓存游戏目录、用户 Mod 目录和 Steam 创意工坊目录中的
  `GetFileAttributesExW` 查询结果。
- 启动期对只读 `CreateFileW` 请求增加 `FILE_FLAG_SEQUENTIAL_SCAN`。
- 启动期缓存 `FindFirstFileW` 与 `FindFirstFileExW` 的失败查询，不保留成功枚举的
  目录句柄。
- 完整遍历过的 `FindFirstFileW` 与 `FindFirstFileExW` 结果会在启动期转为内存目录
  索引，重复扫描直接回放。
- 目录列表仅在相同查询过期或缓存达到条目预算时回收过期项，完成一次遍历不再扫描
  整个缓存表。
- 基础信息级别的 `FindFirstFileExW` 查询使用 `FIND_FIRST_EX_LARGE_FETCH`。
- 请求 1 毫秒系统定时器精度并关闭 Windows 执行速度节流。
- 新初始化的引擎临界区获得 8192 次有界用户态自旋预算，用于吸收短锁交接，
  避免立即进入内核等待。
- 命名普通任务线程和低优先级任务线程分别放置到 P 核和 E 核。普通任务线程使用
  首个 P 核之外的逻辑通道；低优先级线程的优先级不超过 `BELOW_NORMAL`。
- 核心类别亲和性把普通任务线程限制在 P 核集合、低优先级线程限制在 E 核集合，
  Windows 仍可在同类核心之间调度。
- 调度器汇总会记录已跟踪任务线程数、累计 CPU 时间和每线程平均 CPU 时间。
- 普通任务的类别亲和掩码会排除保留给主线程的 P 核通道，线程扩张不会重新占用
  模拟主线程通道。
- 每个命名任务线程会单独关闭 Windows 执行速度节流。
- 可选单通道硬亲和与普通线程提权，供受控性能对比使用。
- 可选的紧凑任务组放置会让同组普通线程共享一个物理 P 核，再轮换到下一个 P 核。
- `vic3_probe.exe` 可在不启动游戏、不修改文件的情况下读取 Victoria 3 版本、
  引擎分支、关键导入函数和 PE 信息。
- `vic3_probe.exe --zlib` 依据已校验的 `.pdata` 函数边界定位静态 zlib 1.2.11
  压缩与解压函数。
- 可选的 zlib 桥可将已校验的 level `1` 压缩流和解压流交给 zlib-ng 2.3.3，
  不改变存档格式。在完成真实游戏内存档/载入验证前，该功能默认关闭。
- ANSI 版 `GetFileAttributesA` 与 `CreateFileA` 在路径可无损转换时复用启动期缓存
  和顺序读取提示，否则直接回落原 API。
- 目录枚举缓存只保留回放所需的元数据和 `MAX_PATH` 文件名，不再为每条记录保留
  两份 `WIN32_FIND_DATAW` 的长文件名数组。
- 原生稳定指针排序钩子已与 Victoria 3 1.15.3 排序器核对。它只对至少 512 个元素的
  连续指针区使用三趟 11 位 LSD 基数排序，其余输入全部回落原函数。离线对比中，
  游戏原有的 32 元素插入排序与归并路径在 256 元素以内仍然更快。
- 离线测试覆盖 PE 解析、特征串扫描、代理转发、插件加载、目录缓存正确性、命中统计
  完整目录枚举回放及全部代理导出接口。压缩测试使用原始 zlib 1.2.11 验证
  zlib-ng 输出对应的明文与 Adler-32。本机存在 Victoria 3 存档时，测试还会解码
  真实 `gamestate` 并验证完整的 zlib-ng 往返。

V3 引擎内部补丁保持显式启用和失败关闭。每个内部热点都必须先通过 Victoria 3
专属特征解析和函数体验证，不能直接套用 HOI4 偏移。

## 构建

需要 Visual Studio 2022 与 MSVC x64 工具链。在仓库目录运行：

```bat
build.bat
```

产物生成在 `dist`。

## 安装

1. 完全退出 Victoria 3。
2. 如果 `binaries` 目录已有 `version.dll`，先备份原文件。
3. 将 `dist\version.dll` 复制到 `D:\Steam\steamapps\common\Victoria 3\binaries`。
4. 将 `dist\plugins` 整个目录复制到同一 `binaries` 目录。
5. 启动游戏后查看 `binaries\plugins\vic3_perf_accel.log`。

加载成功的最后一行应为：

```text
[READY] Victoria 3 Perf Accelerator active
```

需要停用时，删除 `binaries\version.dll` 与 `binaries\plugins\vic3_perf_accel.dll`。如果覆盖过第三方
代理，恢复对应备份。

## 配置

`plugins\vic3_perf_accel.ini` 控制全部功能。`enabled = 0` 可完全旁路插件。文件元数据
缓存和顺序读取提示只在启动窗口内生效，窗口结束后自动旁路。压缩观察由
`[compression] observe` 控制。任务线程绑定由 `[process] steer_worker_threads`、
`worker_thread_cap`、`normal_task_threads` 和 `low_priority_task_threads` 控制。
`compact_task_groups_per_core` 大于零时启用紧凑任务组放置。
`core_class_affinity` 把任务线程限制在 P/E 核类别内；
`normal_task_spill_threshold` 大于零时限制普通线程的绑定数量。
`hard_affinity` 会把线程固定到单条逻辑通道，`normal_thread_above_normal`
把普通线程提升到 above-normal 优先级，二者都用于受控对比。
`[telemetry] sync_counters` 默认关闭，开启后记录临界区进入和线程让出次数。
`[process] critical_section_spin_count` 控制初始化的自旋预算，默认 `8192`；
设为 `0` 时保留 Windows 默认值。
zlib-ng 路径必须设置 `canary = 1`，压缩流仅接受级别与 `canary_level`
完全一致的流，并接受已校验的 zlib 1.2.11 解压流。`bridge_deflate` 和
`bridge_inflate` 可以按方向限制 canary 桥。

`[simulation] stable_sort = 1` 开启稳定指针排序替换，设为 `0` 可保留原版排序器。
`stable_sort_telemetry = 1` 开启每次排序的计数器和遥测导出，默认关闭。
`[simulation] compute_timing = 1` 只记录已校验模拟任务的耗时，不改变任务结果。
配合 `tools\ticktask_report.py --compute-dump` 可以把 TickTask CSV 与插件任务计时
合并，输出调用次数、累计钩子耗时和最长单次调用。

## 验证

```bat
dist\vic3_perf_tests.exe
dist\vic3_probe.exe
```

游戏导出 `ticktask_timings.csv` 后，可以离线汇总模拟任务耗时。`lock_ms` 汇总各条记录中最长的游戏状态持锁时间，不能据此推算等待时间：

```bat
D:\Python313\python.exe tools\ticktask_report.py ticktask_timings.csv
```

需要自动回归检查时加 `--check`；默认阈值为上述持锁时间之和占累计任务耗时不超过 `95%`、单任务占比不超过 `20%`，
超限会返回非零退出码：

```bat
D:\Python313\python.exe tools\ticktask_report.py ticktask_timings.csv --check
```

需要按累计任务耗时排序并查看调用周期时加 `--hotspots`：

```bat
D:\Python313\python.exe tools\ticktask_report.py ticktask_timings.csv --hotspots
```

需要查看同帧执行的 TickTask 冲突对时加 `--conflicts`：

```bat
D:\Python313\python.exe tools\ticktask_report.py ticktask_timings.csv --conflicts
```

需要对比基线和新版导出的 TickTask 指标时加 `--compare`：

```bat
D:\Python313\python.exe tools\ticktask_report.py baseline.csv --compare candidate.csv
```

需要查看帧耗时分布时加 `--frames`：

```bat
D:\Python313\python.exe tools\ticktask_report.py ticktask_timings.csv --frames
```

扫描 Victoria 3 脚本中固定州区域的遍历候选：

```bat
D:\Python313\python.exe tools\scan_state_region_checks.py "D:\Steam\steamapps\common\Victoria 3\game\common" --context ai_strategies
```

生成独立的 AI 策略计算优化 Mod，并做编码与花括号校验：

```bat
D:\Python313\python.exe tools\build_ai_trial.py "D:\Steam\steamapps\common\Victoria 3" work\v3pa_ai_compute
D:\Python313\python.exe tools\verify_vic3_script.py work\v3pa_ai_compute
```

生成的目录包含 `optimization_report.txt`，列出精确替换数量和被修改的文件。

校验文档中的模拟调优参数是否仍与源码一致：

```bat
D:\Python313\python.exe tools\verify_vic3_perf.py
```

集成测试程序固定命名为 `victoria3.exe`，用于验证代理加载、系统版本 API 转发、
文件 API 挂钩、`Vic3PerfGetTelemetry` 命中统计、调度器标量遥测导出中的任务线程
绑定统计和 `READY` 日志：

```bat
dist\victoria3.exe
```

## 后续阶段

当前版本为 0.2.0，模拟速度主线改为游戏内部 AI 策略计算优化。可选
V3PA AI Compute Optimizer 会把 `00_default_strategy.txt` 和
`02_diplomatic_strategies.txt` 中 14 处重复的国家州遍历换成直接州区域查询。
线程亲和、CPU 时间观测和任务线程节流控制、ANSI 文件 API 覆盖、启动缓存与
可按方向选择的 zlib-ng canary 桥作为辅助改动。紧凑目录缓存降低加载窗口内的
内存压力。稳定指针排序在不同数组规模上的基准结果不一致，因此继续保持可选。

- 可重复的模拟基准与 TickTask 性能剖析
- 验证后的 Victoria 3 PhysFS 与脚本引擎内部特征
- 可选 zlib 桥的真实游戏内存档/载入验证
- 本地存档异步落盘
- 在有性能剖析证据后接入渲染与脚本热点
