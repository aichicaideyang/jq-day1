#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 1 ]]; then
    echo "usage: $0 PATH_TO_RECONSTRUCT" >&2
    exit 2
fi

reconstruct=$1
if [[ ! -x "$reconstruct" ]]; then
    echo "reconstruct executable is not runnable: $reconstruct" >&2
    exit 2
fi

tmp_dir=$(mktemp -d "${TMPDIR:-/tmp}/obr-reconstruct.XXXXXX")
trap 'rm -rf "$tmp_dir"' EXIT

cat >"$tmp_dir/order.csv" <<'CSV'
sequenceNo,clockAtArrival,ChannelNo,TransactTime,secid,ApplSeqNum,Side,OrderType,Price,OrderQty
1,1,1,93000000,1,101,1,2,100000,100
2,2,1,93000001,1,102,2,2,100000,100
CSV

cat >"$tmp_dir/trade.csv" <<'CSV'
sequenceNo,clockAtArrival,ChannelNo,TransactTime,secid,ApplSeqNum,ExecType,BidApplSeqNum,OfferApplSeqNum,TradePrice,TradeQty,TradeMoney
3,3,1,93000001,1,103,F,101,102,100000,100,10000000
CSV

"$reconstruct" "$tmp_dir/order.csv" "$tmp_dir/trade.csv" "$tmp_dir/snapshot.csv" \
    >"$tmp_dir/reconstruct.log"

[[ $(wc -l <"$tmp_dir/snapshot.csv") -eq 3 ]]
grep -q '^caa,secid,sno,asn,tst,nts,cvl,cto,' "$tmp_dir/snapshot.csv"
grep -q '^2,1,2,102,93000001,1,100,1000\.00,' "$tmp_dir/snapshot.csv"
grep -q 'events=3 snapshots=2 trades=1 volume_shares=100 turnover_yuan=1000\.00' \
    "$tmp_dir/reconstruct.log"

# The unrelated cancel ends market order 104 and thaws 103. Its fill arrived
# first at the same TransactTime, so the resulting snapshot uses message 5.
cat >"$tmp_dir/order.csv" <<'CSV'
sequenceNo,clockAtArrival,ChannelNo,TransactTime,secid,ApplSeqNum,Side,OrderType,Price,OrderQty
1,1001,1,93000000,300001,101,1,2,100000,100
2,1002,1,93000000,300001,102,1,2,99000,200
3,1003,1,93000000,300001,103,2,2,97100,50
4,1004,1,93000000,300001,104,1,1,0,300
CSV
cat >"$tmp_dir/trade.csv" <<'CSV'
sequenceNo,clockAtArrival,ChannelNo,TransactTime,secid,ApplSeqNum,ExecType,BidApplSeqNum,OfferApplSeqNum,TradePrice,TradeQty,TradeMoney
5,1005,1,93000000,300001,105,F,102,103,99000,50,4950000
6,1006,1,93000000,300001,106,4,101,0,0,100,0
CSV

"$reconstruct" "$tmp_dir/order.csv" "$tmp_dir/trade.csv" "$tmp_dir/snapshot.csv" \
    --cyb-freezing >"$tmp_dir/reconstruct.log"
[[ $(wc -l <"$tmp_dir/snapshot.csv") -eq 5 ]]
grep -q '^1005,300001,5,105,93000000,1,50,495\.00,' "$tmp_dir/snapshot.csv"

# Without the inferred cancellation, the early trade recovery must fail at
# end of input after its speculative snapshot has already been emitted.
head -n 2 "$tmp_dir/trade.csv" >"$tmp_dir/trade_missing_cancel.csv"
if "$reconstruct" "$tmp_dir/order.csv" "$tmp_dir/trade_missing_cancel.csv" \
    "$tmp_dir/missing_cancel_snapshot.csv" --cyb-freezing \
    >"$tmp_dir/missing_cancel.log" 2>&1; then
    echo "expected missing-cancel recovery to fail" >&2
    exit 1
fi

echo "test_reconstruct: passed"
