<div align="center">

<p><img src="docs/assets/marketreplay.svg" width="960" alt="MarketReplay · 撮合引擎验证" /></p>

[![CI](https://github.com/ceeeeb-hao/MarketReplay/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/ceeeeb-hao/MarketReplay/actions/workflows/ci.yml)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-315c90)](docs/build.md)
[![Platforms](https://img.shields.io/badge/platform-Linux%20%7C%20Windows-435979)](docs/build.md)
[![MIT](https://img.shields.io/badge/license-MIT-087f73)](LICENSE)

**用同一份订单逐笔核对两套撮合引擎，找到首次分歧，留下能复现的测试用例。**

[快速开始](#快速开始) · [实测报告](examples/next-lot/README.md) · [Liquibook 案例](#liquibook-集成) · [接入自己的引擎](#接入自己的引擎) · [English](README.md)

</div>

## 还剩 14 手，下一手该和谁成交？

两笔卖单都挂在 100 这个价位。**#40** 先挂 10 手，**#30** 再挂 8 手。
一笔买单吃掉 **#40** 的 4 手。两套引擎的成交记录和剩余总量都相同，教学引擎却把先到的卖单移到了队尾。

| 部分成交后 | 卖单队列（从前到后） | 下一手成交方 |
| --- | --- | --- |
| 参考引擎 | **#40** × 6 → #30 × 8 | **#40** |
| 注入 FIFO 故障的教学引擎 | **#30** × 8 → #40 × 6 | **#30** |

[打开实测报告](examples/next-lot/README.md)，看 MarketReplay 如何在**日志副本**中追加一手买单，验证队列变化是否影响成交。

即使混入 1,000 条无关指令，MarketReplay 也能把 **1,004 条指令缩减到 3 条**，复现队列错位。再保留第 4 条，就能复现成交方错误。

<img src="docs/assets/terminal.gif" width="960" alt="第 603 条指令执行后，错误引擎让 #30 排到了 #40 前面。保留第 201、402、603 条指令即可复现。内置索引引擎通过比对。" />

<details>
<summary>复现终端演示 · 需要 Bash、Python 3 和 jq</summary>

按下方[快速开始](#快速开始)完成构建，再从仓库根目录运行以下命令。
动图取自 Linux 上的 v1.0.0 实际运行记录，用 jq 摘取关键字段，并调整了播放节奏。
两次使用 `faulty-fifo` 的比对都会按预期返回退出码 **1**。

```bash
(
  set -eo pipefail
  root=$PWD
  export PATH="$root/build/release:$PATH"
  work=$(mktemp -d)
  cd "$work"
  echo "$work"
  python3 "$root/examples/noisy_fifo.py" > orders.jsonl
  marketreplay compare --input orders.jsonl | jq -M "{status, commands}"
  marketreplay_demo compare --candidate faulty-fifo \
    --input orders.jsonl | jq -M "{status, seq, difference}" || test "$?" -eq 1
  marketreplay_demo shrink --candidate faulty-fifo \
    --input orders.jsonl --dir repro |
    jq -M "{status, original_count, reduced_count}"
  jq -Mc ".original_seq" repro/manifest.json
  marketreplay_demo compare --candidate faulty-fifo \
    --input repro/input.jsonl | jq -M "{seq, difference}" || test "$?" -eq 1
  marketreplay compare --input repro/input.jsonl | jq -M "{status, commands}"
)
```

终端打印的临时目录下，`repro/input.jsonl` 是[缩减后的输入](docs/shrink.md)。
清单文件记录了三条指令的原序号 **201、402、603**。换回正常的索引引擎，长短两份日志都能通过比对。

</details>

## 快速开始

准备 CMake 3.20+ 和支持 C++20 的编译器。Linux 默认构建还会编译测试，需要 Python 3.8+ 和支持 GNU `--wrap` 的链接器。
另见[中文入门指南](docs/quickstart-zh.md)和 [Windows、依赖及离线构建说明](docs/build.md)。

```sh
git clone --branch main https://github.com/ceeeeb-hao/MarketReplay.git
cd MarketReplay
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release
cmake --build build/release --parallel 4
./build/release/marketreplay compare --input examples/fifo.jsonl
```

内置参考引擎和索引引擎对[这 4 条指令](examples/fifo.jsonl)的处理结果一致，输出中会看到 `"status": "match"`。
以下示例使用 **main** 分支。[v1.0.0 标签](https://github.com/ceeeeb-hao/MarketReplay/tree/v1.0.0)尚未包含 `explain` 和 `probe`。先在新目录里做追加一手的实验。

```sh
./build/release/marketreplay_demo probe --source synthetic --candidate faulty-fifo \
  --input tests/matching/fifo-prefix.jsonl --dir build/next-lot
```

打开 `build/next-lot/summary.md`，也可以直接看[已保存的报告](examples/next-lot/README.md)。
`probe` 返回 **0** 表示实验完成。这里的 `distinguished` 表示追加的一手买单揭示了成交方差异。

### 两套引擎最早在哪里出现分歧？

用 `explain` 分析原始的四条指令。这份日志中最后一笔买单是 **6 手**。每种比对模式都从空订单簿开始。

```sh
./build/release/marketreplay_demo explain --candidate faulty-fifo \
  --input examples/fifo.jsonl --format markdown
```

| [比对模式](docs/verification-report.md) | 首次分歧 | 核对结果 |
| --- | --- | --- |
| 完整队列 | 第 3 条 | `asks[0].order_id` 预期为 40，实际为 30 |
| 逐笔成交 | 第 4 条 | `trades[0].maker` 预期为 40，实际为 30 |
| 聚合深度 | 无 | 双方在价位 100 都剩下 8 手 |

教学故障会按预期返回 **1**。去掉 `--format markdown` 即可获得 JSON 报告。

## Liquibook 集成

### 用三步操作复现一次真实的改单错误

卖方挂出 **10** 手，成交 **4** 手后，再把剩余数量减少 **2** 手。此时，改单回调应该报告哪两个数字？

| [Liquibook #32](https://github.com/enewhuis/liquibook/issues/32) | 改单前 | 改单后 |
| --- | ---: | ---: |
| 修复前的版本 | 10 | 8 |
| 修复后的版本 | **6** | **4** |

[复现上游修复](docs/liquibook-32.md)时，两个版本运行同一个原生测试。只有完整的三步操作能区分它们。
这个实验核对的是回调参数，不能据此推断发生了额外成交。

另一个实验通过[独立适配器](adapters/liquibook/README.md)把真实成交回调与[六组手算用例](tests/matching/README.md)逐笔核对。
适配器只能观察成交。上文的 FIFO 故障由 MarketReplay 教学程序注入。

[在 Linux 上运行两组实验](docs/build.md#optional-liquibook-checks)

## 接入自己的引擎

在 Linux 上，引擎通过标准输入读取请求，通过标准输出返回结果。
可以先试试[独立实现的 Python 引擎](examples/acceptance/python_engine.py)，它只依赖标准库。

```sh
./build/release/marketreplay compare --input examples/fifo.jsonl \
  --adapter ./examples/acceptance/python_engine.py --batch-size 4
```

这次比对应该通过。[完整接入示例](examples/acceptance/README.md)还演示了如何用[安装后的命令行工具](docs/build.md#install-the-cli)复现排队错误、验证崩溃恢复。

## 系统架构

两套引擎按相同顺序处理一份 JSONL 日志。每执行一条指令，比对器就检查一次结果，遇到首次分歧即停。
下图沿用动图中的长日志，因此部分成交发生在第 603 条。

<img src="docs/assets/architecture-zh.svg" width="960" alt="命令日志驱动参考引擎和候选引擎，逐条比对并定位首次分歧。内置和外部引擎都支持失败用例缩减。崩溃恢复和负载测试也复用这份日志。" />

| 想做什么 | 可以检查什么 |
| --- | --- |
| [确定性回放](docs/jsonl.md) | 逻辑时间、撤单、重复请求和[撮合规则](docs/session.md) |
| [比对两套引擎](docs/compare.md) | 逐笔成交或逐单排队信息中的期望值与实际值 |
| [解释差异](docs/verification-report.md) | 首次队列变化、首次成交变化、多次独立运行的结果是否稳定 |
| [缩减失败用例](docs/shrink.md) | 保留必要指令和原始序号，外部用例还可[打包复验](docs/repro.md) |
| [跨版本核对](docs/regress.md) | 旧版外部引擎是否已经存在差异 |
| [生成测试用例](docs/fuzz.md) | 按种子生成订单、检查撮合性质并保存失败输入 |
| [验证崩溃恢复](docs/recovery-evidence.md) | 重试回报中的历史成交和本次新增成交 |
| [接入外部进程](docs/adapter.md) | 自有引擎的响应，以及[行情快照与增量更新](docs/adapter.md#market-data) |
| [负载与回归测试](bench/load.md#locate-periodic-stalls) | 按指令位置定位周期性慢点，区分发送延迟和服务时间 |

核心模型在每个会话中处理一个品种，价格和数量分别用整数价位和手数表示，遵循价格优先、时间优先。
外部进程接入与缩减、复现包、跨版本检查、崩溃测试和定时负载测试需要 Linux。项目用于离线验证，使用合成订单和可信的本地程序，不连接实盘。

[负载对照实验](bench/load.md#controlled-experiments) · [引擎微基准](bench/README.md) · [历史版本](https://github.com/ceeeeb-hao/MarketReplay/tags)

---

[1.x 兼容性](docs/compatibility.md) · [参与贡献](CONTRIBUTING.md) · [更新记录](CHANGELOG.md) · [MIT 许可证](LICENSE) · [第三方声明](THIRD_PARTY_NOTICES.md)


---

📡 Signals: [free trading signals — daily picks](https://194-242-56-10.sslip.io/m/gh)
