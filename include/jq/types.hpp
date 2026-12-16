#pragma once

#include <cstdint>

namespace jq {

using Price = std::int64_t;  // fen per share
using Qty = std::int64_t;    // shares
using OrderId = std::uint64_t;
using Seq = std::uint64_t;
using Channel = std::uint32_t;
using Time = std::int32_t;  // milliseconds since local midnight

enum class Side { Buy, Sell };

} // namespace jq
