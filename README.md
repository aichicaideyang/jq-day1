# OBR · 深市逐笔订单簿重建

`inspect` 检查原始 CSV，`reconstruct` 从同一天、同一标的的委托和成交撤单 CSV 重建五档快照。连续竞价时，限价单、本方最优单和在对手最优档可全额成交的市价单在本地处理后立即生成快照。其余市价单等待关联回报，入场时对手前五档足量的可在首笔跨档成交时提前生成原单快照。撤单 Trade 处理后单独输出快照，成交 Trade 不单独触发快照。最终验收要求输出与参考 CSV 逐字节一致。

默认行为用于深市主板普通交易日。`--cyb-freezing` 开启 2020 年创业板价格笼子分支，冻结和解冻规则见第 1 节。

## 1. 编译和运行

需要 CMake 3.20+ 和支持 C++20 的编译器。对比脚本使用 Python 3.9+ 标准库。以下命令从项目根目录执行，适用于 Linux 和 macOS。输入应包含开盘集合竞价。两份 CSV 共用一套唯一的 `sequenceNo`，每份文件都应按 `sequenceNo` 严格升序排列，`reconstruct` 用双路归并流式回放，不会把整份输入载入内存。发现文件内部乱序或两份文件出现重复序号时会报错。参考文件只供对比使用。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
cmake --build build --target test_reconstruct
orders=data/order.csv
trades=data/trade.csv
reference=data/snapshot.csv
output=build/snapshot.csv

./build/inspect "$orders" "$trades"
./build/reconstruct "$orders" "$trades" "$output" &&
    python3 tools/compare_snapshot.py "$reference" "$output" &&
    cmp "$reference" "$output"
```

`test_reconstruct` 会构建并运行 `tests/test_reconstruct.sh` 的最小回放测试和 `tests/market_order_test.cpp` 的市价单快照时机测试。也可构建后使用 `ctest --test-dir build --output-on-failure` 运行。普通的 `cmake --build build --parallel` 只构建目标，不会自动执行测试。

本分支的创业板价格笼子模式使用 `--cyb-freezing` 开启：

```sh
./build/reconstruct "$orders" "$trades" "$output" --cyb-freezing
```

该模式只在连续竞价阶段检查限价单。买入基准价优先取卖一，卖盘为空时取买一，双方都为空时取 `last price`。卖出基准价优先取买一，买盘为空时取卖一，双方都为空时取 `last price`。价格最小变动单位默认按原始价格值 `100`（0.01 元）计算。超出 2020 年创业板有效竞价范围的订单进入冻结索引，不进入五档，但仍在到达时输出一行盘口未变化的 Snapshot。价格进入范围后，当前可解冻的买单按价格从高到低、卖单按价格从低到高处理，同价位按原始 `sequenceNo` 先后解冻并立即参与撮合。每处理一笔订单都会重新计算其余冻结订单的可解冻状态。解冻动作本身不输出 Snapshot。后续有效 Order 或 Cancel 的 Snapshot 反映解冻后的盘口。撤单移除当前最优价位并改变最优价时，也会先处理可解冻订单，再输出撤单 Snapshot。冻结期间的撤单使用原始 `ApplSeqNum` 从冻结索引删除。

创业板模式下，连续竞价 `F` 如果与本地预测成交不一致，会暂存到当前 `TransactTime` 结束。相同 `TransactTime` 内出现能改变最优价并使冻结订单解冻的撤单时，先完成解冻撮合，再逐条确认暂存成交。确认成功后，相关撤单 Snapshot 使用第一条暂存成交的 `caa/sno/asn/tst`，盘口和累计成交统计使用完整处理后的状态。同一个 `TransactTime` 仍可输出多行 Snapshot。时间切换时没有相关撤单，或暂存成交无法确认，回放返回原始 `trade mismatch`。

输出路径会被覆盖，请与参考文件分开。`reconstruct` 在第一处撮合错误停止，返回非零退出码，已输出的快照只用于定位问题。上述命令用 `&&` 避免继续比对不完整的输出。

`inspect` 汇总中的 `orders`、`trades`、`cancels` 分别统计委托、成交和撤单记录。`reconstruct` 输出总事件数 `events` 和快照行数 `snapshots`。两者的 `trades`、`volume_shares`（股）和 `turnover_yuan`（元）均为全天值，应相同。最后一行快照不含收盘集合竞价的成交，所以可能小于全天汇总。

先判断 Snapshot 是否可能由每条连续竞价 Order 触发，可以运行：

```sh
python3 tools/count_continuous_orders.py "$orders" --snapshot "$reference"
```

脚本会分别输出上午、下午和全天连续竞价订单数、Snapshot 数据行数及两者差值。Snapshot 行数只去掉表头，不会按 `caa` 或其他字段过滤。

如果订单数和 Snapshot 行数对不上，可以进一步按 `caa` 检查每行 Snapshot 的事件来源：

```sh
python3 tools/analyze_snapshot_sources.py \
    "$orders" "$trades" "$reference" \
    --details build/snapshot_sources.csv
```

脚本按 `Snapshot.caa == Order.clockAtArrival` 或 `Snapshot.caa == Trade.clockAtArrival` 精确匹配，分别统计来自 Order、来自 Trade、同时匹配两类事件和没有精确来源的行。明细文件会记录 Snapshot 行号、CAA、来源、事件数量和序号引用。它用于确认触发来源，不能判断没有精确匹配的行是否由延迟、时间单位或其他采样规则产生。

要进一步区分成交 Trade 和撤单 Trade，可以运行：

```sh
python3 tools/analyze_snapshot_triggers.py \
    "$orders" "$trades" "$reference" \
    --details build/snapshot_triggers.csv
```

这个脚本把 `ExecType=F` 分类为 `TradeF`，把 `ExecType=4` 分类为 `TradeCancel`，输出 Order、TradeF、TradeCancel 及组合来源的 Snapshot 行数。明细会保留匹配事件的行号、序号、委托号和交易所时间。

要直接按 Snapshot 的 `asn` 判断它引用的是哪类输入消息，可以运行：

```sh
python3 tools/analyze_snapshot_asn.py \
    "$orders" "$trades" "$reference" \
    --details build/snapshot_asn.csv
```

脚本用 Snapshot 的 `asn` 和两份输入的 `ApplSeqNum` 匹配，分别统计普通 Order、成交 `TradeF`、撤单 `TradeCancel`、未知和重复匹配。明细会同时列出 Snapshot 的 `caa/sno/tst` 以及命中的输入文件行号、`sequenceNo`、`clockAtArrival` 和 `TransactTime`。如果 Snapshot 的 `asn` 命中 `TradeF`，说明该行的触发元数据确实引用了成交消息，需要再结合 `caa`、交易时段和前后消息检查是否存在同一 `ApplSeqNum` 重复或快照边界规则变化。

要检查连续竞价期间的撤单是否能在 Snapshot 中找到，可以运行：

```sh
python3 tools/check_continuous_cancel_snapshots.py \
    "$trades" "$reference" \
    --details build/continuous_cancel_snapshots.csv
```

脚本只统计 `TransactTime` 位于 `[09:30,11:30)` 或 `[13:00,14:57)` 的 `ExecType=4`。它分别按撤单的 `ApplSeqNum`、`sequenceNo`、`clockAtArrival` 与 Snapshot 的 `asn`、`sno`、`caa` 做严格匹配，并列出没有 `asn` 匹配的撤单。明细还会给出撤单前后按 `sno` 排序的 Snapshot，便于检查“撤单消息晚到，但 Snapshot 沿用前一笔成交元数据”的情况。严格 `asn` 检查可加 `--strict-asn`，发现缺失时返回 1。

要统计创业板价格笼子回放中的冻结订单峰值，并检查一次解冻是否同时包含买卖两侧，可以运行：

```sh
python3 tools/analyze_frozen_orders.py \
    "$orders" "$trades" \
    --details build/frozen_order_thaws.csv
```

脚本按 `sequenceNo` 回放两份 CSV，使用默认价格最小变动单位 `100`（0.01 元），输出冻结订单的最高数量、峰值事件、解冻批次数，以及按触发事件汇总的买卖两侧混合解冻次数。明细文件记录每个解冻批次的触发事件、解冻订单号、价格、原始序号和解冻后的冻结数量。脚本会保存全部冻结订单，五档深度不作为冻结区的数量上限。

要估计 `BookSide::index_` 的活跃订单数量，可以对多个标的同时运行：

```sh
python3 tools/analyze_active_orders.py \
    --dataset 000001 data/000001/order.csv data/000001/trade.csv \
    --dataset 000002 data/000002/order.csv data/000002/trade.csv \
    --dataset 300001 data/300001/order.csv data/300001/trade.csv \
    --write-config build/active_order_capacity.json
```

脚本按 `sequenceNo` 流式归并输入，模拟连续竞价订单进入盘口、成交和撤单，输出每个标的的 `book_active_peak`、事件平均活跃数量和峰值序号。`book_active` 对应 `BookSide::index_` 中仍有剩余数量的订单号。`open_active` 额外包含等待市价单回报的订单，用于诊断。`recommended_initial_reserve` 按最大峰值增加 25% 后向上取二的幂次。脚本不实现创业板价格笼子和同一 `TransactTime` 的延迟恢复，因此创业板的 `book_active_peak` 按冻结订单仍在盘口中计数，适合作为偏保守的容量上界。JSON 文件保留每个标的的明细和整体建议值。

要检查合并后的事件流中，市价委托后面的第一条记录是否为其 Trade，可以运行：

```sh
python3 tools/check_market_sequence.py \
    "$orders" "$trades" \
    --details build/market_sequence.csv
```

脚本把两份 CSV 按 `sequenceNo` 合并排序，然后检查每条 `OrderType=1` 后面的第一条记录是否来自 `trade.csv`。它分别统计成交 `F`、撤单 `4`、下一条仍为 Order、输入结束和关联委托号不一致的情况。`reference_match` 会核对买单的 `BidApplSeqNum`、卖单的 `OfferApplSeqNum` 和 `secid`，`ChannelNo` 只写入明细供定位。检查结果异常时默认仍返回 0，便于先查看完整统计。增加 `--strict` 后，只要下一条不是 Trade 或关联不一致就返回 1，输入文件格式错误仍返回 2。

要列出重建结果相对参考文件多出的 `caa`，可以运行：

```sh
python3 tools/find_extra_snapshot_caa.py \
    "$reference" build/reconstructed.csv \
    --details build/extra_snapshot_caa.csv
```

脚本按 `caa` 的出现次数比较两份 Snapshot，输出重建文件中多出的行号、`caa`、`sno`、`asn` 和 `tst`。它也会统计参考文件中缺失的行，便于同时检查行数差异。

| 你做了什么 | 接下来执行什么 |
| --- | --- |
| 换数据、调整命令行参数 | 直接运行相应的可执行程序，传入新的文件路径 |
| 修改 `.cpp`、`.hpp` 或增加日志 | `cmake --build build --parallel`，然后重新运行 |
| 修改 `CMakeLists.txt` | 执行构建命令，Make 或 Ninja 会按需重新配置 |
| 想打断点 | 按第 3 节创建单独的 `build-debug` 目录 |

## 2. 用原始 CSV 验证解析结果

沿用上面的 `orders` 和 `trades` 变量，先导出明细，再用 Python 3 对照原始文件。脚本只用标准库，以 UTF-8 读取 CSV。

```sh
./build/inspect "$orders" "$trades" --trace-orders > build/order_trace.csv
./build/inspect "$orders" "$trades" --trace-trades > build/trade_trace.csv
python3 tools/compare_order.py "$orders" build/order_trace.csv
python3 tools/compare_trade.py "$trades" build/trade_trace.csv
```

脚本按原始记录顺序逐行比较，按列名取两份 CSV 的共有字段，允许列顺序不同。成功时打印行数和参与比较的字段，发现不同时报告第一处差异。退出码为 0 表示相同，1 表示有差异，2 表示参数或文件格式错误。

| 检查项 | 预期关系 |
| --- | --- |
| 行数 | 去掉表头后，委托行数等于 `orders`，成交撤单行数等于 `trades + cancels` |
| 证券、频道、序号与时间 | 两份文件均使用 `secid`，其余 `ChannelNo`、`ApplSeqNum`、`sequenceNo`、`clockAtArrival` 和 `TransactTime` 应一致 |
| 价格与数量 | `Price` 和 `TradePrice` 使用 N13(4) 整数，脚本直接比较文本。源值 `150300` 导出为 `150300`，撤单源值 `0` 导出为 `0`。`100.00` 股对应整数 `100` |
| 委托类型 | `Side`、`OrderType` 与原数据对应。小写 `u` 统一输出为 `U` |
| 成交与撤单 | 按 `ExecType`、`BidApplSeqNum` 和 `OfferApplSeqNum` 逐项核对。Trade 明细附带 `nts`（累计成交笔数）、`cvl`（累计成交股数）和 `cto`（累计成交额，单位元），仅 `F` 增加这三项 |

`cto` 使用原始成交的 `TradeMoney` 字段，不再重新用价格和数量推导。`TradeMoney` 是 N18(4) 的定点金额，内部单位为万分之一元。例如 `10250000` 表示 `1025.0000` 元。本地预测撮合在还没有原始成交回报时仍按成交价和数量累计。累计金额在展示时四舍五入到两位小数。累计字段按第 5 节与参考 Snapshot 对照。用电子表格查看时，把长序号和时间列设为文本，避免丢失末位数字。

## 3. 调试

### 定位首处撮合差异

```sh
./build/reconstruct "$orders" "$trades" "$output" \
    --trace-internal-trades build/internal_trades.csv 2>build/reconstruct.log
cat build/reconstruct.log
tail -n 3 "$output"
```

`--trace-internal-trades` 按入账顺序写出连续竞价的成交，一笔一行。默认模式下，限价单、本方最优单和在对手最优档可全额成交的市价单写本地预测成交。跨档后提前撮合的市价单先写已收到的 `F`，再写余量的预测成交。其余市价单写实际采用的 `F`。也可搭配第 5 节的两种对照模式。明细路径应与两份输入 CSV 和快照输出路径分开。回放因 `trade mismatch` 等错误停止时，明细可能含有尚待回报确认的预测成交。

```csv
ExecType,BidApplSeqNum,OfferApplSeqNum,TradePrice,TradeQty,OrderApplSeqNum,OrderClockAtArrival,nts,cvl,cto
```

`OrderApplSeqNum` 和 `OrderClockAtArrival` 对应触发成交的主动 Order。用它们找到该委托和对应的快照，再用 `BidApplSeqNum`、`OfferApplSeqNum`、`TradePrice`、`TradeQty` 核对原始 Trade 中连续竞价的 `ExecType=F` 记录。`TradePrice` 保留原始整数，例如 `150600` 表示 15.06 元。`TradeQty` 为股数。后三列是该笔成交后的当日累计值，包含开盘集合竞价的成交，`cto` 以元显示两位小数。

1. 用日志里的 `ApplSeqNum`、`clockAtArrival` 找到触发错误的消息。若报 `unknown order`，先按买卖委托引用回查原单，确认文件包含开盘集合竞价以及撤单前的委托记录。
2. 若报 `trade mismatch`，对比 `expected` 和 `actual` 的买卖委托号、原始价格和股数。若有预测成交，还会打印主动委托的编号和到达时间。盘口日志按最优价向外列出最多五档，价格以万分之一元计。
3. 若显示 `expected none`，检查实际成交引用的主动单类型。若为市价单，按 `sequenceNo` 检查回报是否晚于下一笔委托，并核对委托号。若文件结束时仍有 `unconfirmed` 记录，先查第一笔待确认成交的两侧委托和原始 Trade。

在 [撮合代码](src/matching_engine.cpp) 的 `MatchingEngine::confirm_fill` 里设置条件断点，可以查看当前成交回报和待核对的预测成交。将 `105` 换成出错的成交消息编号。

```sh
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug
cmake --build build-debug --target reconstruct --parallel
lldb -- ./build-debug/reconstruct "$orders" "$trades" build-debug/snapshot.csv
```

```text
breakpoint set -n jq::MatchingEngine::confirm_fill -c 'trade.ApplSeqNum == 105'
run
frame variable trade
frame variable this->pending_fills_
continue
```

### 定位一条记录

将委托明细和日志分别保存，查看表头、第一条记录及汇总。

```sh
./build/inspect "$orders" "$trades" --trace-orders > build/debug_orders.csv 2> build/order.log
head -n 2 build/debug_orders.csv
cat build/order.log
```

启用明细时，标准输出只写 CSV，汇总和诊断写入标准错误。成功退出码为 0，读取或校验失败为 1，参数错误为 2。失败时先看日志中的文件名、行号和字段名，丢弃未完整写出的明细。比如日志提示第 17 行有问题，可执行 `sed -n '1p;17p' "$orders"` 同时查看表头和那一行。

### 只打印指定委托的日志

在 `src/csv.cpp` 顶部加上 `#include <iostream>`，在 `Reader::parse()` 的 `return order;` 前临时插入以下代码。把 `2011` 和 `101` 替换为要查的频道号和委托号。[src/csv.cpp](src/csv.cpp)

```cpp
if (order.ChannelNo == 2011 && order.ApplSeqNum == 101) {
    std::cerr << location()
              << "ApplSeqNum=" << order.ApplSeqNum
              << " Side=" << static_cast<char>(order.Side)
              << " Price_raw=" << order.Price
              << " OrderQty=" << order.OrderQty << '\n';
}
```

只需增量编译，然后把日志单独保存。调试完删除临时代码，再增量编译一次。

```sh
cmake --build build --target inspect --parallel
./build/inspect "$orders" "$trades" 2> build/debug.log
cat build/debug.log
```

### 用 LLDB 打条件断点

装有 LLDB 时可以直接看变量，无需添加日志。首次调试先创建 Debug 构建，以后修改代码只需重复第二行。

```sh
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug
cmake --build build-debug --target inspect --parallel
lldb -- ./build-debug/inspect "$orders" "$trades"
```

进入 LLDB 后逐行输入，把条件里的 `101` 换成目标委托号。命中断点后查看该笔委托的编号和价格。

```text
breakpoint set -f csv.cpp -p "return order;" -c "order.ApplSeqNum == 101"
run
frame variable order.ApplSeqNum order.Price
continue
quit
```

调试成交时，把断点位置改为 `return trade;`，条件改为 `trade.ApplSeqNum == 104`，再查看 `trade.TradePrice` 和 `trade.TradeQty`。

## 4. 输入格式

第一行必须为表头。列名区分大小写、非空且唯一，允许调整列序、添加额外列。每行列数与表头一致。逗号分隔，一行一条记录，支持 LF、CRLF、文件开头的 UTF-8 BOM 和带双引号的字段。引号中的逗号与双写引号按 CSV 规则处理。暂不支持跨行字段。

读取器按表头定位深市逐笔字段。只转换下表中使用的字段，其余列只参与分列和行宽校验。

下表列出的字段均为必填。[Order 和 Trade](include/jq/events.hpp) 的成员名直接对应 CSV 表头。若外部列名不同，修改 [Reader::read_header()](src/csv.cpp) 的列名绑定即可。

| 内容 | 委托文件 | 成交撤单文件 | 解析约定 |
| --- | --- | --- | --- |
| 源序号 | `sequenceNo` | `sequenceNo` | 两份 CSV 共用的唯一正整数，允许跳号。回放按此列升序 |
| 到达时间 | `clockAtArrival` | `clockAtArrival` | 保留非负整数值，暂按微秒解释 |
| 交易所时间 | `TransactTime` | `TransactTime` | 日内时间 `HHMMSSmmm`，按 `uint64_t` 原样读取并导出 |
| 证券代码 | `secid` | `secid` | `uint32_t`，两份文件的所有记录使用同一证券代码 |
| 消息记录号 | `ApplSeqNum` | `ApplSeqNum` | 两表均为本条消息的正整数记录号。委托表上同时作为委托号 |
| 原委托引用 | — | `BidApplSeqNum`、`OfferApplSeqNum` | 成交时两侧均为正数，撤单时仅被撤一侧为正数，另一侧填 0 |
| 类型 | `OrderType` | `ExecType` | 委托 1 市价、2 限价、U 本方最优，兼容小写 u。成交 F，撤销 4 |
| 方向 | `Side` | 由委托引用确定 | 1 买，2 卖 |
| 价格 | `Price` | `TradePrice` | 按 N13(4) 原始整数读取，单位为万分之一元。撤单的价格不参与成交额累计 |
| 数量 | `OrderQty` | `TradeQty` | 暂按股读取，100 和 100.00 均为 100 股，非整股报错 |
| 成交金额 | — | `TradeMoney` | 必填的 N18(4) 原始整数，单位为万分之一元。原始 `F` 成交使用该字段累计 `cto`，撤单金额不参与累计 |
| 频道 | `ChannelNo` | `ChannelNo` | 必填，32 位无符号整数 |

以深交所现货集中竞价逐笔行情为准，市价编码 1 只标识市价大类。解析为 `OrderType::Market`，撮合子类型需要其他信息。买卖委托索引在同一交易日、同一频道内对应原委托的 `ApplSeqNum`。原始深交所逐笔委托和成交共用频道内的消息记录号。按单标的过滤后允许跳号。假设一笔成交的 `ApplSeqNum=104`，买卖委托分别是 101 和 103，查原单用 101 和 103。

Order 和 Trade CSV 的价格使用 N13(4) 原始整数，例如 `150300` 表示 15.03 元。参考快照的价格以元表示。`TransactTime` 只含时、分、秒和毫秒，省略前导零。例如 `93001123` 表示 `09:30:01.123`。

字段位宽按输入范围和计算范围选取。`secid` 和 `ChannelNo` 是非负标识，32 位足够。`sequenceNo`、`ApplSeqNum` 及两侧委托引用用 `uint64_t` 容纳大序号。`TransactTime` 用 `uint64_t` 存储数字编码。`clockAtArrival` 用 `int64_t`，便于表示带符号的时间差。价格、数量和成交额内部用 `int64_t` 定点或整数表示，支持计算差值以及累计较大的股数和金额。

股票成交量的业务单位是股。深交所原始 Binary 协议的 `Qty` 为 N15(2)，100 股直接导出为原始整数时写作 `10000`。当前解析要求 CSV 数量已经换算成股。`inspect` 从 `ExecType=F` 记录累计成交量和金额。

参考深交所《[Binary 行情数据接口规范 Ver1.17](https://www.szse.cn/marketServices/technicalservice/interface/P020250328368568358456.pdf)》第 4.5.5、4.5.6、5.1、5.3 节，以及《[新一代交易系统 FAQ](https://www.szse.cn/marketServices/technicalservice/introduce/P020180328467244590967.pdf#page=45)》第三部分第 14 问。

## 5. 逐行验证 Snapshot

参考 Snapshot 和重建结果都是 CSV 文件。已确认表头共 30 列，按以下顺序输出。

```csv
caa,secid,sno,asn,tst,nts,cvl,cto,lpr,opx,bp5,bp4,bp3,bp2,bp1,ap1,ap2,ap3,ap4,ap5,bs5,bs4,bs3,bs2,bs1,as1,as2,as3,as4,as5
```

`compare_snapshot.py` 检查表头，按各文件内唯一的 `caa` 对齐。`caa` 逆序时，脚本在内存中按 `caa` 排序，并保留原始行号。输出缺行、多行、每个字段的差异次数，并报告首处差异的行号和事件编号。对齐行的字段按文本比较，`15.1` 和 `15.10` 会被判为不同。退出码为 0 表示字段相同，1 表示有差异，2 表示输入错误。用 `cmp` 检查原文件的行顺序、编码、引号、换行等字节差异。生成文件用逗号分隔、无 BOM、LF 结尾。

```sh
python3 tools/compare_snapshot.py "$reference" "$output"
cmp "$reference" "$output"
```

没有输出且退出码为 0 表示两个文件逐字节一致。退出码为 1 表示内容不同，先检查首处差异所在行的格式和字段值，再按 `caa` 回查对应的委托、成交或撤单。退出码大于 1 时检查文件路径和读取权限。

触发快照的 Order 或撤单 Trade 的五个字段原样写入 `caa`、`secid`、`sno`、`asn` 和 `tst`。`tst` 和 `TransactTime` 都采用 `HHMMSSmmm` 格式。验证时按 `caa` 对齐连续竞价的委托和撤单，逐项核对其余四个值。

| 快照列 | 第一版取值 | 现场验证方法 |
| --- | --- | --- |
| `caa` | 触发该快照的 Order 或撤单 Trade 的 `clockAtArrival` | 核对同一条触发消息的时间值 |
| `secid` | `trade.csv` 第一条记录的 `secid` | 整个 Snapshot 文件使用同一个证券代码 |
| `sno` | `sequenceNo` | 选取 `sequenceNo` 和 `ApplSeqNum` 不同的消息核对 |
| `asn` | 触发消息自身的 `ApplSeqNum` | 撤单取 Trade 自身的编号 |
| `tst` | `TransactTime` | 按原始整数逐行核对，例如 `93001123` 表示 09:30:01.123 |
| `nts` / `cvl` / `cto` | 当日累计成交笔数、成交量、成交额 | Order 触发的快照应计入该单所有即时成交。对照撮合明细核对笔数、股数以及原始 `TradeMoney` 之和，本地尚未收到回报的预测成交按价格乘数量累计 |
| `lpr` / `opx` | 最新成交价 / 开盘价 | 首笔成交后再找一次换价成交，前者跟随最新成交，后者保持首笔成交价。另查未开盘时的填充值 |
| `bp5…bp1` / `ap1…ap5` | 买卖五档价格 | CSV 按 bp5 到 bp1、再按 ap1 到 ap5 输出，内部仍按买一到买五提取 |
| `bs5…bs1` / `as1…as5` | 各档可见委托总量 | CSV 按 bs5 到 bs1、再按 as1 到 as5 输出，内部仍按买一到买五提取 |

买卖两侧分别取最优的五个可见价位。不足五档时，空缺档位的价格和数量均填 0，CSV 中价格写作 `0.00`，数量写作 `0`。例如卖盘只有三档时，`ap4`、`ap5` 为 `0.00`，`as4`、`as5` 为 `0`。

### 开盘时的成交统计与价格

开盘集合竞价用真实 `ExecType=F` 更新成交统计，进入连续竞价时承接这部分累计值。当日首笔成交价写入 `opx`，此后保持不变。`lpr` 取截至该快照的最新成交价。核对首行时，先计入开盘集合竞价的真实成交，再计入截至该快照对应委托的连续竞价撮合结果。

默认版本不增加 `--prev-close` 参数。创业板价格笼子分支按当前约定直接使用 `last price`，如果当日尚无成交则跳过价格笼子判断。后续真实数据需要前收盘价时，再增加独立配置输入。

### 回放顺序与交易阶段

- 两份 CSV 中的委托、成交和撤单统一按 `sequenceNo` 升序回放。读取器对两个已经排序的输入做双路归并，每个文件只保留一条当前记录，发现文件内部乱序或合并后的重复序号会报错。快照随回放按 `sno` 升序写出。`caa` 取触发消息的原始 `clockAtArrival`，可以逆序。
- 用每条事件的 `TransactTime` 判断交易阶段。开盘和收盘集合竞价按真实 Trade 更新订单簿和成交统计，只在连续竞价输出快照。连续竞价以外的市价委托直接跳过，避免零价市价单进入集合竞价盘口。

[is_continuous](include/jq/matching_engine.hpp) 使用两个左闭右开区间 `[09:30, 11:30)` 和 `[13:00, 14:57)`。例如一笔限价委托的交易所时间为 `145659999`（14:56:59.999），到达时间为 `14:57:00.001`，仍按连续竞价处理并输出快照。午休保留订单簿及累计值。

### 连续竞价市价单的处理方式

直接运行第 1 节的 `reconstruct` 即可。CSV 读取端对两个已排序文件做 `sequenceNo` 双路归并，撮合引擎逐条接收事件。默认模式处理市价单时无需提前读取后续消息。以下规则用于拟合参考快照，仍需真实数据验证。

收到 `OrderType=1` 时，买单检查卖一，卖单检查买一。若该档剩余总量大于等于委托量，且 `Price` 为零或允许在该价成交（买价不低于卖一、卖价不高于买一），则在处理 Order 时按同价 FIFO 撮合。即使刚好吃完整档，也会先处理连锁解冻，再用原 Order 的 `caa/secid/sno/asn/tst` 生成一张快照。后续成交回报只做逐笔校验。

若最优档不足，引擎按入场时对手方前五个价位的挂单量判断整单能否成交。非零 `Price` 仍限制可成交范围。只收到初始最优价上的成交时，余量可能按对手方最优价挂回，仍需等待。首笔跨档成交排除了这种情况。若前五档足量，引擎按 FIFO 核对并入账已收到的成交，再本地撮合未收到回报的余量，处理解冻后生成一张原单快照。后续 `F` 只校验预测部分。五档从委托入场时起算，吃掉卖一或买一后不会把原第六档补进来。市价申报类型见[深交所《交易规则（2020 年 12 月修订）》第 3.3.4 条](https://www.szse.cn/lawrules/rule/repeal/rules/P020231230545293899442.pdf#page=9)。

例如卖一到卖四分别为 10.00 元 100 股、10.01 元 100 股、10.02 元 100 股、10.03 元 300 股。市价买入 500 股，收到卖一的成交时继续等待。收到卖二的成交时，已能预测卖三成交 100 股、卖四成交 200 股，立即生成包含这四笔成交的原单快照。

等待回报期间按以下顺序处理。

1. `PendingMarket` 保存原委托、入场时的对手方最优价和前五档内完成整单所需的最后一档价格（不足时记 0）。此时先不动盘口、不输出快照。
2. 同一证券内，买单以 `BidApplSeqNum`、卖单以 `OfferApplSeqNum` 关联原单的 `ApplSeqNum`。收集关联成交 `F`，满足上述跨档条件或累计成交量达到委托量时立即结算。收到关联撤单 `4` 时，核对撤销量等于未成交余量后结算。
3. 若仍在等待，遇到下一笔新委托、跨交易时段的消息或输入结束时，先结算当前市价单。等待期间收到的无关撤单留到该单结算后按序处理。
4. 结算时先按价格优先、同价先进先出核对所有 `F` 的对手方委托号、价格和可成交量，再逐笔扣减对手方委托、更新成交统计。没有最终撤单的市价单有多笔成交时，先完成成交、解冻及解冻撮合，再只输出一行原单快照，包含全部即时成交和解冻后的盘口状态。若最后收到关联撤单，成交只更新内部状态，最终只用撤单 Trade 的字段输出一行。每个 Snapshot 的 `secid` 取触发它的 Order 或 Trade 事件的 `secid`，其余触发字段仍按原事件处理。若市价单尚未完成就遇到下一笔 Order，先结算其已收到的成交并让下一笔 Order 的 Snapshot 承接盘口状态，不单独输出旧市价单 Snapshot。连续竞价的真实撤单另用该条 Trade 的字段输出一行。

| 结算时已收到的关联回报 | 余量处理 | 快照 |
| --- | --- | --- |
| 全部成交 | 无余量 | 原单一行 |
| 首笔跨档成交，入场前五档可覆盖整单 | 预测剩余成交，后续逐笔校验 | 解冻处理后立即生成原单一行 |
| 部分成交，收到余量撤单 `4` | 撤销余量 | 仅撤单一行，成交统计在该行更新 |
| 零成交，收到全撤 `4` | 全撤 | 仅撤单一行 |
| 零成交，无 `4` | 暂按全额成交或撤销（FOK）失败处理，丢弃原单 | 不输出 |
| 部分成交，仅吃完入场时对手方最优一档，无 `4` | 余量按该价挂入本方，沿用原委托号 | 原单一行 |
| 部分成交，无法提前结算，跨档或最优一档仍有挂量，无 `4` | 暂撤余量并向标准错误写警告 `Ambiguous market remainder without cancel` | 原单一行 |

例如一笔 500 股的市价买单，回报依次为 15.03 元成交 300 股、15.04 元成交 200 股。收到第二条成交时输出原单快照，`nts` 增加 2，`cvl` 增加 500 股，`cto` 增加 7517.00 元，`lpr` 为 15.04 元。若最后一条回报是撤销余量，则成交只更新内部状态，最终只输出撤单快照。

### 真实数据待核查

可用第 1 节的 `analyze_snapshot_triggers.py` 查参考快照的 `caa` 来源，再按委托号回查原始 Trade。仅凭零成交且无回报无法确认委托子类型。

- 最优五档即时成交剩余撤销、即时成交剩余撤销（IOC）有余量时，是否都有自动撤单 `4`？
- 部分成交后自动撤单时，参考结果只输出撤单快照，成交统计在该行体现。
- 部分成交且无 `4` 时，仅吃完最优一档的余量是否挂回本方？查五档数量和后续对原委托号的引用。对日志中出现警告的订单，核实余量是否直接撤销。
- 零成交且无 `4` 时，参考文件是否确实跳过原单快照？
- 按 `sequenceNo` 排序后，市价单的即时成交和自动撤单是否都在下一笔独立委托之前到齐？

### 市价单对照实验

两个可选参数保留旧的预测逻辑。对零价市价单，`--market-sweep` 逐档扫盘，`--market-opposite-best` 固定在入场时的对手方最优价。两个模式均将带价市价单按委托价范围内的 FOK 处理。可以用独立文件对照。

```sh
./build/reconstruct "$orders" "$trades" build/opposite-best.csv --market-opposite-best &&
    python3 tools/compare_snapshot.py "$reference" build/opposite-best.csv &&
    cmp "$reference" build/opposite-best.csv
```

### 连续竞价撮合结果核对

本地撮合（包括最优档足量的市价单和跨档后预测的余量）按每笔被动委托记录预测成交，逐笔更新盘口和成交统计。`F` 回报依次核对买卖委托号、成交价和成交量，核对成功后移除对应预测，不重复入账或生成快照。如果同一笔预测被拆成多条回报，逐笔校验会报差异。

`OrderType=U` 取本方最优价，本方无报价时不入簿，同时登记全量自动撤单。原 Order 的快照行为保持不变，后续收到对应的 `ExecType=4` 回报时由自动撤单索引处理并输出撤单快照。

例如一笔买单与两笔卖单分别成交 300 股和 200 股，应依次核对两条 Trade。第一条回报只需匹配第一笔预测的 300 股，无需与整笔买单的 500 股比较。

发现首处撮合差异时立即停止回放，打印触发事件的 `clockAtArrival` 和 `ApplSeqNum`、相关委托、预测成交、实际成交和当前买卖五档。连续竞价的成交既无法关联当前市价单，也没有对应预测时，或回放结束仍有预测成交未获确认时，也按差异报告。

## 6. 公开样本验证的范围

采用 2026-07-24 的深市主板[委托及撤单](https://huggingface.co/datasets/phields/a-share-l2-market-depth/tree/a4e9d04144f152f49ce77f75b40d099cb89bb7de)和[成交](https://huggingface.co/datasets/phields/a-share-l2-trades/tree/3495da9917aecd97531b7badf2c6bae423015dcb)。六只股票的原始样本均存在找不到原委托的撤单或成交，直接回放会停止。为单独检查撮合，测试时剔除了缺失委托以及与它们直接或间接成交的所有订单及关联回报。保留记录的价格、数量和委托号不变。公开源没有真实到达时间，测试按原消息编号顺序构造了 `clockAtArrival` 和 `sequenceNo`。

引入市价单最优档提前撮合前，默认模式在六个子集上共输出 **174,354 行快照**，与独立 Python 程序推算的 CSV 逐字节一致。对照程序按真实成交的买卖委托号将成交量和成交额计入主动委托，独立维护各价位的挂量，只在连续竞价的委托和撤单事件输出快照。这些子集的 **809 笔市价单均全额成交**，无法用来验证零成交、自动撤单或余量挂回。

下表保留早期版本的对照结果。当时成交回报也输出快照，因此行数与当前版本不同。

| 市价单处理 | 引用完整的子集 | 与独立推算结果逐字节相同的快照行数 |
| --- | --- | ---: |
| 早期版本的默认扫盘 | 六个子集均通过 | 257,400 |
| `--market-opposite-best` | 000068、000069、000159、000563 通过，000166、000421 在跨档成交处停止 | 134,955 |

例如 000421 的一笔 600 股市价买单，先在 5.25 元成交 100 股，再在 5.26 元成交 500 股。`--market-opposite-best` 只预测第一档，第二档的真实回报会触发 `trade mismatch`。这个实验能检验撮合和统计逻辑。完整交易日的委托覆盖、真实到达顺序、快照触发规则和字节格式仍需在目标数据机上用第 1 节命令验收。
