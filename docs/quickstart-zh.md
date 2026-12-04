# MarketReplay 中文快速开始

假设你用价格索引重写了一套撮合引擎。新版的最优报价和总挂量都正确，能否保证同价排队的第一笔卖单仍然优先成交？下面用四笔合成委托演示如何验证。

## 编译并测试

在仓库根目录执行以下命令。需要 CMake 3.20 以上版本和支持 C++20 的编译器。初次配置优先使用本机的 nlohmann_json 3.11+，找不到时会下载并校验固定版本的头文件。离线编译请提前安装该依赖。

```sh
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build/release --parallel 4
ctest --test-dir build/release --output-on-failure
```

Windows 使用 LLVM-MinGW 时，将 clang++、mingw32-make、CMake 加入 PATH，首次配置时在第一行末尾加上 `-G "MinGW Makefiles" -DCMAKE_CXX_COMPILER=clang++`。切换工具链时另选空构建目录。

## 安装与独立验收

使用当前源码和上面的构建目录，执行以下命令安装到项目下的本地目录。Windows 下请使用实际构建路径和 `marketreplay.exe`。新版验证命令需要使用 main 分支，历史标签 v1.0.0 保留原有功能。

```sh
cmake --install build/release --prefix build/install
build/install/bin/marketreplay --version --json
build/install/bin/marketreplay compare --input build/install/share/marketreplay/examples/fifo.jsonl
```

Linux 上可以只带走整个安装目录，用 Python 3.8 以上版本在新目录复验。无需测试版二进制或第三方 Python 包。

```sh
python3 build/install/share/marketreplay/examples/acceptance/check.py build/install/bin/marketreplay
```

脚本先接入独立的 Python 撮合实现，再接入故意破坏 FIFO 的版本，最后单独验证内置写入进程崩溃后的恢复。预期完整比较在第 3 条报告队首错误，成交比较在第 4 条报告成交方错误，聚合比较仍然通过。恢复水位为 3，重试新增成交数为 0，最终水位为 4。末行应为 `PASS`。

`--version --json` 中程序版本为 `1.0.0`，日志格式仍为 `1`，规则仍为 `0.2.0`。Linux 的进程协议为 `1`，其他平台显示 `null`。旧版有效命令日志无需改头部。外部引擎漏传回执字段、把数字字符串写成数字等情况现在由比较器返回 3，合法回报与参考结果不同时返回 1。详见[稳定契约与迁移说明](compatibility.md)。

## 先比较两套正常实现

Linux 也可以使用[与 CI 相同的构建脚本](build.md#linux-test-profiles)。例如执行
`bash scripts/test-linux.sh gcc-release` 后，将下方命令中的 `build/release`
换成 `build/gcc-release`。Clang 如果报找不到 `-lstdc++`，先用
`clang++-18 -v` 确认它选中的 GCC 版本，再安装对应版本的 libstdc++ 开发包。

```sh
./build/release/marketreplay compare --reference reference --candidate indexed --input examples/fifo.jsonl
```

两端从空状态开始，按相同顺序处理[四条命令](../examples/fifo.jsonl)。参考端每次扫描挂单，候选端通过价格表定位最优价，再按同价队列顺序撮合。预期得到 `"commands": "4"` 和 `"status": "match"`。

## 再观察同一个错误何时暴露

测试程序故意将部分成交的卖单移到同价队尾。请分别执行以下三条命令。前两条返回退出码 1 是预期行为。

```sh
./build/release/marketreplay_demo compare --candidate faulty-fifo --mode full --input examples/fifo.jsonl
./build/release/marketreplay_demo compare --candidate faulty-fifo --mode trades --input examples/fifo.jsonl
./build/release/marketreplay_demo compare --candidate faulty-fifo --mode aggregate --input examples/fifo.jsonl
```

| 模式 | 结果 | 为什么 |
| --- | --- | --- |
| full | 第 3 条，`asks[0].order_id` | ID 40 卖出 4 手后剩 6 手，应继续排第一。错误实现把 ID 30 提到了队首 |
| trades | 第 4 条，`trades[0].maker` | 此时才有买家与错误的卖家成交 |
| aggregate | 四条均一致 | 两端最终都在价格 100 剩下 8 手，聚合数量看不到成交分配 |

报告中的 `seq` 是输入序号。首行是文件头，所以第 3 条委托对应 `line` 4。先看 `difference` 的预期值和实际值，再用 `reference_view`、`candidate_view` 核对两边的状态。最近四条输入保存在 `context`，完整复现仍需保留原始日志。

## 用自己的场景验证

```sh
./build/release/marketreplay generate --scenario retry --seed 42 --rounds 100 --output retry.jsonl
./build/release/marketreplay compare --input retry.jsonl --output comparison.json
```

输出路径须尚不存在。比较器退出码 0 表示所选范围内一致，1 表示观测到分歧，2 表示参数或输入格式错误，3 表示读写或执行失败。业务拒单会参与比较。两端结果一致仍需手算案例验证共同规则。更多示例见[比较指南](compare.md)与[日志格式](jsonl.md)。

## 把 1,004 条命令缩减成可复现的小案例

v0.7.0 的 `shrink` 能保留触发同一故障的关键命令。下面使用测试程序注入同价队列错误。请为每次运行选择新的导出目录。

```sh
python3 examples/noisy_fifo.py > build/noisy.jsonl
./build/release/marketreplay_demo shrink --input build/noisy.jsonl --candidate faulty-fifo --mode full --dir build/queue-case
./build/release/marketreplay_demo compare --candidate faulty-fifo --input build/queue-case/input.jsonl
```

完整队列模式只需原序号 201、402、603。将第二条命令改为 `--mode trades --dir build/trade-case` 后，还会保留 804。最后的比较命令预期返回 1，说明故障仍能重现。导出目录包含缩减日志、原序号映射、验证结果和重跑说明。

`one_minimal` 表示在依赖合法的前提下，再删任何单条都无法保留同一故障。搜索预算不足或试跑超时时只标记 `best_found`。分享前检查保留下来的订单信息。

Linux 上可以组合多个序号和故障点。下面的命令运行 2 个序号 × 2 个阶段 × 3 次，共 12 次，逐组记录失败频率和退出状态。

```sh
./build/release/marketreplay matrix --input examples/fifo.jsonl --at 1,3 --stages mid-frame,after-sync --repeat 3 --seed 42
```

省略序号和阶段会遍历所有组合。建议从短日志开始。详见[故障矩阵与缩减指南](shrink.md)。

## 验证写入进程崩溃后的恢复（Linux）

从 v0.6.0 开始，Linux 默认测试还需要 Python 3.8 以上版本。使用本机文件系统，在仓库根目录执行以下命令。

```sh
./build/release/marketreplay verify-recovery --input examples/fifo.jsonl --crash-at 3 --stage after-sync --dir build/crash-demo
./build/release/marketreplay inspect-recovery --dir build/crash-demo
```

父进程在第 3 条命令的预写日志（WAL）同步后终止写入子进程，此时只收到 2 条确认。恢复阶段只使用快照和 WAL。报告里的 `recovered.watermark` 应为 3，卖单 40 仍在卖单 30 前面。再次投递第 3 条后，`duplicate_deliveries` 为 1，`duplicate_trades` 为 0。

验证器随后继续执行第 4 条。第二个命令只读检查最终目录，水位应为 4。每次验证请用一个新目录，省略 `--dir` 可使用临时目录。把阶段换成 `mid-frame` 可以观察半帧被忽略，换成 `before-rename` 或 `after-rename` 可以比较快照切换前后。详见[恢复指南](recovery.md)。仅验证 Linux 单写者进程退出，不承诺断电恢复或消息恰好投递一次。

## 接入独立进程与验证行情

Linux 上可以将候选引擎换成独立进程。示例程序通过标准输入输出运行索引引擎，下面的命令把四条委托合并发出，并在每条执行后分别比较回执、队列和活动订单 ID。

```sh
./build/release/marketreplay compare --input examples/fifo.jsonl --adapter ./build/release/marketreplay_adapter --batch-size 4
./build/release/marketreplay feed --input examples/fifo.jsonl --drop-at 2
```

第一条应返回 `match`。第二条也适用于 Windows。它模拟第 2 条行情丢失，第 3 条直接发布 14 手的完整快照，第 4 条再更新为 8 手。增量给出变动价位的最新总量，零表示删除该价位。

适配器只用于可重置的离线仿真。批次中途断连后，驱动器可重启一次，静默重放已确认的前缀并核对指纹，再重试中断的批次。外部进程回报只表示内存中已执行。详见[协议和交付边界](adapter.md)。

## 复测一次优化

对上面的输入运行 `./build/release/marketreplay_bench retry.jsonl`。吞吐量只覆盖索引引擎处理命令的阶段，包含订单管理、去重和回执构造。解析、序列化、逐条延迟分别测量，不能把引擎吞吐当成端到端吞吐。

v0.5.0 对照了撤单时重新查找价格和直接缓存价位迭代器两种策略。默认沿用前者。完整克隆仓库并在 Linux 上安装构建依赖和 Python 3 后，可运行 `bash bench/reproduce.sh 4`，将 4 改为本机允许使用的逻辑 CPU 编号。见[实验报告和原始数据](../bench/README.md)。

## 负载与回归检测（Linux）

先生成 5,000 条包含重复投递的命令，再用短时突发观察队列。每次请选择新的输入文件和输出目录。建议在空闲的 Release 构建环境中运行。

```sh
./build/release/marketreplay generate --scenario retry --rounds 1000 --seed 42 --output build/load.jsonl
python3 -B bench/load.py --build build/release --input build/load.jsonl \
  --profile burst --rate 50000 --service-us 6 --dir build/burst-test
```

负载按命令数量分成三段，每秒计划到达 5 万、40 万、5 万条。每条命令额外增加 6 微秒服务时间用于校准。打开 `report.json`，对比各阶段结束时的待确认数 `pending_at_end` 和尚未入队数 `unsent_at_end`。检查 `counts.unfinished`、`counts.timed_out` 和分位数的样本量，避免遗漏尚未完成的慢请求。

用 `--candidate build/release --pairs 5` 加入同版本对照，去掉延迟参数可观察误报。正式测量用 `--cpus 2,4` 等参数指定本机可用的两个不同物理核心。该工具只验证本机内存确认路径。完整口径、阈值与复测数据见[压测指南](../bench/load.md)。


---

📡 daily picks: [https://194-242-56-10.sslip.io/m/gh](https://194-242-56-10.sslip.io/m/gh)
