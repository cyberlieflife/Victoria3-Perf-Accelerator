# Victoria 3 性能加速插件 `v0.3.0`（`1.15.3 x64`）

[English](README.md) | **简体中文**

面向 **Victoria 3 `1.15.3`（Windows x64 / Steam）** 的原生 C++20 运行时加速插件。它由一个 `version.dll` 代理和一个插件组成，不修改游戏或 Mod 的脚本文件。

发行配置只开启 Windows 定时器设置与稳定指针排序替换，其余功能一律关闭。

## 相对 0.2.0 的清理

0.2.0 默认配置在开发机实机启动时卡在游戏初始化阶段，之后恢复了 0.1.x 安装。由于未能定位到单一 Hook，0.3.0 直接把 0.2.0 时期的实验性运行路径从构建中移除，不再以开关形式保留：

- 移除 zlib-ng 压缩桥及其解析器；
- 移除 7 个任务计时 Hook（`simulation_compute`）；
- 移除 `EnterCriticalSection` / `SwitchToThread` 锁与让出计数 Hook；
- 从插件和 ini 中移除 0.2.0 独有的任务放置参数（核心类别亲和、硬亲和、普通线程优先级提升、任务执行调优、溢出阈值）。

0.1.x 已有选项（任务线程引导、启动 I/O 缓存、临界区自旋调优）仍保留在代码里，但发行默认全部关闭。0.3.0 二进制本身尚未在游戏内运行。

## 发行运行配置（`v0.3.0`）

| 子系统 | 发行状态 | 说明 |
|---|---|---|
| 模拟计算 | **开启** | 稳定指针排序替换，含有序与接近有序快路径 |
| 进程定时器 | **开启** | 1 ms 定时精度，关闭本进程执行速度节流 |
| 任务引导、启动 I/O 缓存、临界区自旋 | 关闭 | 0.1.x 已有选项，保留但按需开启 |
| 哈希查找改写 | 关闭 | 实验性，离线基准未更快 |
| 帧限速让出 | 关闭 | 实验性时钟钩子让出，按需开启 |

## 模拟计算

替换目标是已校验的 1.15.3 构建中 RVA `0x1079DC0` 的排序函数。Hook 检查构建标识、目标前缀、连续 `begin`/`end` 范围、`count == end - begin`、`capacity >= count`、稳定标记以及 64 MiB 工作区预算；任一检查不通过就调用原版排序器。只有元素数不少于 512 个元素的调用才会进入优化路径。

键是对象偏移 `0x18` 处的 32 位值。发行路径扫描一遍键，同时记录 `changed_bits` 与相邻键的下降次数。

1. **有序快路径。** 没有下降说明键非递减，数组已是稳定排序结果，直接返回。
2. **接近有序快路径。** 当 `count <= 65536` 且下降次数不超过 `count / 32 + 1` 时，用有预算的稳定插入排序收尾（元素移动上限 `2 * count`）。超预算时保留已完成的稳定置换，重新扫描键后继续走基数路径；相等键之间永不交换顺序。
3. **基数路径。** 其他输入使用三趟 11 位 LSD 的稳定基数排序，只执行发生变化的位段，仅前缀趟携带键，需要三趟时最后一趟直接写回调用方数组。

## 实验性开关（默认全部关闭）

- `hash_lookup = 1` 把 RVA `0x850830` 的 16 位 FNV 查找替换为等价 C++ 实现（探测上限、哨兵回落与默认槽保持一致）。离线差分测试对照从 1.15.3 映像映射出的原函数；微基准显示改写版并不比原版快，不建议开启游玩。
- `frame_pacer_yield_interval = N`（N 大于 0）挂接 RVA `0x682060` 的时钟换算函数，只有调用方是帧限速自旋循环（返回地址 RVA `0x37C0BEC`）时，每第 N 次读时钟调用一次 `SwitchToThread`。用调度让出换取自旋 CPU 下降，尚无实机测量。
- `stable_sort_telemetry = 1` 记录每次排序的计数。

## 安装与配置

要求：Victoria 3 Steam 1.15.3 Windows x64，Windows 10 或 11 x64。宿主标识：image size `0x612F000`、timestamp `0x6B0D428D`、checksum `0x05FCB40A`。未知构建只加载代理，不启用内部 Hook。

1. 退出 Victoria 3，备份 `Victoria 3\binaries` 下已有的 `version.dll`。
2. 解压 `Victoria3-Perf-Accelerator-v0.3.0-win64.zip`，让 `version.dll` 与 `plugins\` 位于 `binaries` 下。
3. 正常启动游戏。卸载时删除 `binaries\plugins\vic3_perf_accel.dll` 并恢复备份的 `version.dll`。

配置文件是 `plugins\vic3_perf_accel.ini`（UTF-8 无 BOM），发行文件与 `config/vic3_perf_accel.ini` 内容一致：

```ini
[general]
enabled = 1

[process]
timer_resolution = 1
power_throttling = 1
main_thread_p_core = 0
main_thread_above_normal = 0
steer_worker_threads = 0
worker_thread_cap = 0
normal_task_threads = 0
low_priority_task_threads = 0
compact_task_groups_per_core = 0
lower_background_priority = 0
critical_section_spin_count = 0

[loading]
file_attribute_cache = 0
startup_window_sec = 180
cache_ttl_ms = 5000
max_cache_entries = 100000
sequential_read_hint = 0
directory_miss_cache = 0
directory_listing_cache = 0
max_directory_entries_per_listing = 8192
max_cached_directory_entries = 32768
large_fetch_hint = 0
extra_root_1 =
extra_root_2 =

[simulation]
stable_sort = 1
stable_sort_telemetry = 0
hash_lookup = 0
frame_pacer_yield_interval = 0
```

`[general] enabled = 0` 完全旁路插件，`stable_sort = 0` 保留原版排序器。

## 构建与验证

需要 Visual Studio 2022 的桌面 C++ 工作负载。

```bat
build.bat
D:\Python313\python.exe tools\verify_vic3_perf.py
D:\Python313\python.exe tools\package_release.py
```

`build.bat` 用 MSVC x64 编译 MinHook、插件、代理、探针与测试程序，并运行单元测试、只读的 Victoria 3 可执行文件探针以及代理宿主注入测试。`verify_vic3_perf.py` 检查发行 ini、代码回落值、README 版本与基数排序参数。

本版本记录的离线证据：全部单元测试通过（排序差分与稳定性、有序、接近有序、重复键、逆序与预算中止用例；哈希查找与映射原函数的逐项等价；帧限速让出的间隔状态机与 Hook 校验）。基准数字只代表子系统，0.3.0 没有同存档开关对照的游戏内数据，不宣称时间流速提升。

本机游戏安装已恢复到任务前状态，工作区改动未创建提交。

## 许可

本项目使用 MIT 许可。MinHook 使用 BSD 2-Clause。仓库 `third_party` 中保留的 zlib 源码目录只作历史留存并保留其 zlib 许可，不再编译进插件。
