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

echo "test_reconstruct: passed"
