# Day 1 · 深市逐笔 CSV 读取与检查

`jq_inspect` 读取同一天、同一标的的 Order 和 Trade 两个 CSV，分别输出解析明细和成交统计。**Day 1 用原始 CSV 校验解析结果。** 后续 OrderBook 以参考 Snapshot 为准，核对盘口、成交统计和最终的二进制输出。当前程序不撮合，也不生成快照。

## 1. 编译和运行

需要 CMake 3.20 或更新版本和支持 C++20 的编译器。以下命令都从 `jq-day1` 根目录执行，适用于 Linux 和 macOS 上的 Make 或 Ninja 构建。

### 第一次用合成样例跑通

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
./build/jq_inspect tests/smoke/sze_order.csv tests/smoke/sze_trade.csv
```

预期输出如下。

```text
orders=4 trades=2 cancels=2 volume_shares=300 turnover_yuan=3073.00
```

样例中两笔成交分别为 10.25 元 × 100 股和 10.24 元 × 200 股，合计 3073.00 元。两笔撤单只增加 `cancels`。

需要运行自动测试时，执行 `ctest --test-dir build --output-on-failure`。测试使用仓库自带的合成数据。换用真实文件时，保留 `tests/smoke/` 和 CMake 中的预期结果。

### 运行真实数据

第一个参数是委托文件，第二个参数是成交撤单文件。每次运行一个标的。把下面两行路径换成实际文件位置即可。

```sh
orders=data/order.csv
trades=data/trade.csv
./build/jq_inspect "$orders" "$trades"
```

| 你做了什么 | 接下来执行什么 |
| --- | --- |
| 换数据、调整命令行参数 | 直接运行 `./build/jq_inspect` 并传入两个文件路径 |
| 修改 `.cpp`、`.hpp` 或增加日志 | `cmake --build build --target jq_inspect --parallel`，然后重新运行 |
| 修改测试代码 | `cmake --build build --parallel`，然后运行 CTest |
| 修改 `CMakeLists.txt` | 执行构建命令，Make 或 Ninja 会按需重新配置 |
| 想打断点 | 按第 3 节创建单独的 `build-debug` 目录 |

## 2. 直接用 CSV 验证解析结果

沿用上面的 `orders` 和 `trades` 变量，先导出明细，再用 Python 3 对照原始文件。两个脚本只用标准库，以 UTF-8 读取 CSV。

```sh
./build/jq_inspect "$orders" "$trades" --trace-orders > build/order_trace.csv
./build/jq_inspect "$orders" "$trades" --trace-trades > build/trade_trace.csv
python3 tools/compare_order.py "$orders" build/order_trace.csv
python3 tools/compare_trade.py "$trades" build/trade_trace.csv
```

脚本按原始记录顺序逐行比较，按列名取两份 CSV 的共有字段，允许列顺序不同。成功时打印行数和参与比较的字段，发现不同时报告第一处差异。退出码为 0 表示相同，1 表示有差异，2 表示参数或文件格式错误。

| 检查项 | 预期关系 |
| --- | --- |
| 行数 | 去掉表头后，委托行数等于 `orders`，成交撤单行数等于 `trades + cancels` |
| 序号与时间 | 同一输入行的 `channelNo`、`ApplSeqNum`、`sequenceNo` 和 `clockAtArrival` 数值应一致。`TransactTime` 和提供的 `SecurityID` 保留原文 |
| 价格与数量 | `Price` 和 `TradePrice` 使用 N13(4) 整数，脚本直接比较文本。源值 `150300` 导出为 `150300`，撤单源值 `0` 导出为 `0`。`100.00` 股对应整数 `100` |
| 委托类型 | `Side`、`OrdType` 与原数据对应，原始 `OrderType` 也与导出的 `OrdType` 比较。小写 `u` 统一输出为 `U` |
| 成交与撤单 | 按 `ExecType`、`BidApplSeqNum` 和 `OfferApplSeqNum` 逐项核对。Trade 明细附带 `nts`（累计成交笔数）、`cvl`（累计成交股数）和 `cto`（累计成交额，单位元），仅 `F` 增加这三项 |

`cto` 以元输出，累计金额在展示时四舍五入到两位小数。样例第一笔成交的 `ApplSeqNum` 是 104，`TradePrice` 为 `102500`，`TradeQty` 为 `100`，`cto` 为 `1025.00`。用电子表格查看时，把证券代码、序号和时间列设为文本，避免丢失前导零或末位数字。

## 3. 调试

### 定位一条记录

合成样例的第一笔委托来自频道 2011，委托号为 101。下面将明细和日志分别保存，显示表头和第一条记录。

```sh
./build/jq_inspect tests/smoke/sze_order.csv tests/smoke/sze_trade.csv \
    --trace-orders > build/sample_orders.csv 2> build/order.log
head -n 2 build/sample_orders.csv
cat build/order.log
```

启用明细时，标准输出只写 CSV，汇总和诊断写入标准错误。成功退出码为 0，读取或校验失败为 1，参数错误为 2。失败时先看日志中的文件名、行号和字段名，丢弃未完整写出的明细。比如日志提示第 17 行有问题，可执行 `sed -n '1p;17p' "$orders"` 同时查看表头和那一行。

### 只打印指定委托的日志

在 [src/csv.cpp](src/csv.cpp) 顶部加上 `#include <iostream>`，在 `Reader::parse()` 的 `return order;` 前临时插入以下代码。使用自己的数据时，替换频道号和委托号。

```cpp
if (order.channelNo == 2011 && order.ApplSeqNum == 101) {
    std::cerr << location()
              << "ApplSeqNum=" << order.ApplSeqNum
              << " Side=" << static_cast<char>(order.Side)
              << " Price_raw=" << order.Price
              << " OrderQty=" << order.OrderQty << '\n';
}
```

只需增量编译，然后把日志单独保存。调试完删除临时代码，再增量编译一次。

```sh
cmake --build build --target jq_inspect --parallel
./build/jq_inspect tests/smoke/sze_order.csv tests/smoke/sze_trade.csv 2> build/debug.log
cat build/debug.log
```

### 用 LLDB 打条件断点

装有 LLDB 时可以直接看变量，无需添加日志。首次调试先创建 Debug 构建，以后修改代码只需重复第二行。

```sh
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug
cmake --build build-debug --target jq_inspect --parallel
lldb -- ./build-debug/jq_inspect tests/smoke/sze_order.csv tests/smoke/sze_trade.csv
```

进入 LLDB 后逐行输入。样例会在 `return order;` 处停下，应看到委托号 101 和价格 102500（10.2500 元）。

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

除 `SecurityID` 外，下表中列出的字段都需要提供。[Order 和 Trade](include/jq/events.hpp) 的成员名直接对应 CSV 表头。若外部列名不同，修改 [Reader::read_header()](src/csv.cpp) 的列名绑定即可。

| 内容 | 委托文件 | 成交撤单文件 | 解析约定 |
| --- | --- | --- | --- |
| 源序号 | `sequenceNo` | `sequenceNo` | 保留源序号，两表的编号范围待核对 |
| 到达时间 | `clockAtArrival` | `clockAtArrival` | 保留非负整数值，暂按微秒解释 |
| 交易所时间 | `TransactTime` | `TransactTime` | 必填，读取十进制数字到 `uint64_t`，明细按原字段宽度恢复前导零 |
| 证券代码 | `SecurityID` | `SecurityID` | 可选 `uint32_t`，明细按原字段宽度恢复前导零。如有此列，每行必须有值，两个文件中出现的代码必须一致 |
| 消息记录号 | `ApplSeqNum` | `ApplSeqNum` | 两表均为本条消息的正整数记录号。委托表上同时作为委托号 |
| 原委托引用 | — | `BidApplSeqNum`、`OfferApplSeqNum` | 成交时两侧均为正数，撤单时仅被撤一侧为正数，另一侧填 0 |
| 类型 | `OrdType`，兼容 `OrderType` | `ExecType` | 委托 1 市价、2 限价、U 本方最优，兼容小写 u。成交 F，撤销 4 |
| 方向 | `Side` | 由委托引用确定 | 1 买，2 卖 |
| 价格 | `Price` | `TradePrice` | 按 N13(4) 原始整数读取，单位为万分之一元。撤单的价格不参与成交额累计 |
| 数量 | `OrderQty` | `TradeQty` | 暂按股读取，100 和 100.00 均为 100 股，非整股报错 |
| 频道 | `channelNo` | `channelNo` | 必填，32 位无符号整数 |

以深交所现货集中竞价逐笔行情为准，市价编码 1 只标识市价大类。解析为 `OrderType::Market`，撮合子类型需要其他信息。买卖委托索引在同一交易日、同一频道内对应原委托的 `ApplSeqNum`。原始深交所逐笔委托和成交共用频道内的消息记录号。按单标的过滤后允许跳号。例子中第一笔成交的 `sequenceNo=4`，`ApplSeqNum=104`，买卖委托分别是 101 和 103。同频道归并看 104，查原单用 101 和 103。

Order 和 Trade CSV 的价格使用 N13(4) 原始整数，例如 `150300` 表示 15.03 元。参考快照的价格以元表示。当前 `TransactTime` 按纯数字输入处理，例如 `20220615093000000` 或 `093000123`。

字段位宽按输入范围和计算范围选取。`SecurityID` 和 `channelNo` 是非负标识，32 位足够。`sequenceNo`、`ApplSeqNum` 及两侧委托引用用 `uint64_t` 容纳大序号。`TransactTime` 用 `uint64_t` 存储数字编码。`clockAtArrival` 用 `int64_t`，便于表示带符号的时间差。价格、数量和成交额内部用 `int64_t` 定点或整数表示，支持计算差值以及累计较大的股数和金额。

股票成交量的业务单位是股。深交所原始 Binary 协议的 `Qty` 为 N15(2)，100 股直接导出为原始整数时写作 `10000`。当前解析要求 CSV 数量已经换算成股。只累计 `ExecType=F` 的数量和金额。

参考深交所《[Binary 行情数据接口规范 Ver1.17](https://www.szse.cn/marketServices/technicalservice/interface/P020250328368568358456.pdf)》第 4.5.5、4.5.6、5.1、5.3 节，以及《[新一代交易系统 FAQ](https://www.szse.cn/marketServices/technicalservice/introduce/P020180328467244590967.pdf#page=45)》第三部分第 14 问。

## 5. 后续 OrderBook 的验证

生成 Snapshot 后，先确认参考文件的输出时机和计量单位，再核对记录数、记录顺序及各字段。若发现差异，定位第一条不一致的快照，回查附近的委托、成交和撤单。最终用相同的二进制布局写出文件，以逐字节一致作为验收标准。

下表是根据缩写提出的候选含义，尚未拿到参考快照验证。核对时先选一段连续竞价，避开集合竞价、停牌和跨时段边界。

| 快照列 | 候选含义 | 现场验证方法 |
| --- | --- | --- |
| `caa` | 触发该快照的 Order 或 Trade 的 `clockAtArrival` | 核对同一条触发消息的时间值 |
| `secid` | 证券标识 | 换标的核对，注意内部编号、市场前缀和前导零 |
| `sno` / `asn` | `sequenceNo` / 消息自身的 `ApplSeqNum` | 选两个序号明显不同的成交、撤单和新增委托。检查是否指向同一条输入，或为快照单独编号 |
| `tst` | `TransactTime` 或快照采样时间 | 检查同毫秒多笔成交和无成交的时段，比较是否落在固定时间间隔 |
| `nts` / `cvl` / `cto` | 当日累计成交笔数、成交量、成交额 | 区间内只有一笔成交时，增量应为 1、成交量、成交价乘成交量。只撤单时均不变。先统一单位 |
| `lpr` / `opx` | 最新成交价 / 开盘价 | 首笔成交后再找一次换价成交，前者跟随最新成交，后者保持首笔成交价。另查未开盘时的填充值 |
| `bp1…5` / `ap1…5` | 买卖五档价格 | 非空档买价递减、卖价递增，1 档最优 |
| `bs1…5` / `as1…5` | 各档可见委托总量 | 找一笔同价格的部分撤单，确认对应价格聚合量减少的数值，区别股数与订单笔数 |

按同一事件边界对照 `trade_trace.csv` 和快照的 `nts`、`cvl`、`cto`。两边的成交额都以元表示。若快照从连续竞价开始且首行已有成交累计，核对时需要把开盘集合竞价的成交计入。
