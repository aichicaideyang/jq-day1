#include "csv.hpp"

#include <algorithm>
#include <charconv>
#include <stdexcept>
#include <system_error>

namespace jq {
namespace {

using Header = std::array<std::string_view, 7>;
constexpr Header order_header{"seq", "time", "id", "side", "type", "price", "qty"};
constexpr Header trade_header{"seq", "time", "type", "buy_id", "sell_id", "price", "qty"};

[[noreturn]] void invalid(std::string_view field, std::string_view reason) {
    throw std::invalid_argument(std::string(field) + ": " + std::string(reason));
}

template<class Integer>
Integer parse_integer(std::string_view value, std::string_view field) {
    Integer parsed{};
    auto end = value.data() + value.size();
    const auto result = std::from_chars(value.data(), end, parsed);
    if (result.ec != std::errc{} || result.ptr != end) {
        invalid(field, "expected an integer within range");
    }
    return parsed;
}

Time parse_time(std::string_view value) {
    if (value.size() != 12 || value[2] != ':' || value[5] != ':' || value[8] != '.') {
        invalid("time", "expected HH:MM:SS.mmm");
    }
    const auto hours = parse_integer<unsigned>(value.substr(0, 2), "time");
    const auto minutes = parse_integer<unsigned>(value.substr(3, 2), "time");
    const auto seconds = parse_integer<unsigned>(value.substr(6, 2), "time");
    const auto millis = parse_integer<unsigned>(value.substr(9, 3), "time");
    if (hours >= 24 || minutes >= 60 || seconds >= 60) {
        invalid("time", "clock value out of range");
    }
    return static_cast<Time>(((hours * 60 + minutes) * 60 + seconds) * 1000 + millis);
}

Side parse_side(std::string_view value) {
    if (value == "B") return Side::Buy;
    if (value == "S") return Side::Sell;
    invalid("side", "expected B or S");
}

OrderType parse_order_type(std::string_view value) {
    if (value == "L") return OrderType::Limit;
    if (value == "I") return OrderType::MarketIOC;
    if (value == "U") return OrderType::OwnBest;
    invalid("type", "expected L, I or U");
}

} // namespace

Reader::Reader(const std::filesystem::path& path, Input input)
    : path_(path), file_(path, std::ios::binary), input_(input) {
    if (!file_) throw std::runtime_error(path_.string() + ": cannot open input");
    try {
        read_header();
    } catch (const std::invalid_argument& error) {
        throw std::invalid_argument(path_.string() + ": line 1: " + error.what());
    }
}

bool Reader::read_line() {
    if (!std::getline(file_, line_)) {
        if (file_.bad() || !file_.eof()) throw std::runtime_error(path_.string() + ": input read error");
        return false;
    }
    ++line_number_;
    if (line_.ends_with('\r')) line_.pop_back();
    return true;
}

void Reader::split_line() {
    fields_.clear();
    std::string_view remaining(line_);
    if (remaining.find_first_of(std::string_view("\"\0", 2)) != remaining.npos) {
        invalid("CSV", "quotes and NUL bytes are outside the normalized format");
    }
    for (;;) {
        const auto comma = remaining.find(',');
        fields_.push_back(remaining.substr(0, comma));
        if (comma == remaining.npos) return;
        remaining.remove_prefix(comma + 1);
    }
}

void Reader::read_header() {
    if (!read_line()) invalid("header", "missing");
    if (line_.starts_with("\xef\xbb\xbf")) line_.erase(0, 3);
    split_line();
    width_ = fields_.size();
    for (std::size_t i = 0; i < width_; ++i) {
        if (fields_[i].empty() ||
            std::find(fields_.begin(), fields_.begin() + static_cast<std::ptrdiff_t>(i), fields_[i])
                != fields_.begin() + static_cast<std::ptrdiff_t>(i)) {
            invalid("header", "empty or duplicate column name");
        }
    }
    const auto& names = input_ == Input::Orders ? order_header : trade_header;
    for (std::size_t i = 0; i < names.size(); ++i) {
        const auto column = std::find(fields_.begin(), fields_.end(), names[i]);
        if (column == fields_.end()) invalid(names[i], "required header column is missing");
        columns_[i] = static_cast<std::size_t>(column - fields_.begin());
    }
    const auto channel = std::find(fields_.begin(), fields_.end(), "channel");
    if (channel != fields_.end()) channel_col_ = static_cast<std::size_t>(channel - fields_.begin());
}

Event Reader::parse() const {
    const auto field = [this](std::size_t i) { return fields_[columns_[i]]; };
    const auto seq = parse_integer<Seq>(field(0), "seq");
    const auto time = parse_time(field(1));
    const auto price = parse_integer<Price>(field(5), "price");
    const auto qty = parse_integer<Qty>(field(6), "qty");
    if (seq == 0) invalid("seq", "must be positive");
    if (qty <= 0) invalid("qty", "must be positive");
    std::optional<Channel> channel;
    if (channel_col_) channel = parse_integer<Channel>(fields_[*channel_col_], "channel");

    if (input_ == Input::Orders) {
        const auto id = parse_integer<OrderId>(field(2), "id");
        if (id == 0) invalid("id", "must be positive");
        const auto side = parse_side(field(3));
        const auto type = parse_order_type(field(4));
        if (type == OrderType::Limit && price <= 0) invalid("price", "limit orders require a positive price");
        if (type != OrderType::Limit && price != 0) invalid("price", "I and U require zero");
        return {seq, time, channel, Submission{side, {id, price, qty, seq}, type}};
    }

    const auto buy = parse_integer<OrderId>(field(3), "buy_id");
    const auto sell = parse_integer<OrderId>(field(4), "sell_id");
    if (field(2) == "T") {
        if (buy == 0) invalid("buy_id", "a trade requires a buy order");
        if (sell == 0) invalid("sell_id", "a trade requires a sell order");
        if (price <= 0) invalid("price", "trades require a positive price");
        return {seq, time, channel, Fill{buy, sell, price, qty}};
    }
    if (field(2) == "C") {
        if ((buy == 0) == (sell == 0)) invalid("buy_id/sell_id", "a cancel requires exactly one order ID");
        if (price != 0) invalid("price", "cancels require zero");
        return {seq, time, channel, Cancel{buy != 0 ? Side::Buy : Side::Sell, buy != 0 ? buy : sell, qty}};
    }
    invalid("type", "expected T or C");
}

std::optional<Event> Reader::next() {
    if (!read_line()) return std::nullopt;
    try {
        split_line();
        if (fields_.size() != width_) invalid("CSV", "column count does not match the header");
        return parse();
    } catch (const std::invalid_argument& error) {
        throw std::invalid_argument(path_.string() + ": line " + std::to_string(line_number_) + ": " + error.what());
    }
}

} // namespace jq
