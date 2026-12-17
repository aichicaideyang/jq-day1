#pragma once

#include <cstdint>

namespace jq {

using Price = std::int64_t;  // 10^-4 yuan per share, SZSE N13(4)
inline constexpr Price price_units_per_yuan = 10'000;
using Qty = std::int64_t;    // shares
using OrderId = std::uint64_t;
using Seq = std::uint64_t;
using Channel = std::uint32_t;
using SecurityId = std::uint32_t;

enum class Side : char { Buy = '1', Sell = '2' };

} // namespace jq
