#include "csv.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <unordered_set>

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

// Read decimal text directly into fixed-point units. Extra trailing zeroes
// are harmless, but rounding a nonzero digit would change the event.
std::int64_t parse_decimal(std::string_view value, std::string_view name, unsigned decimals) {
    const auto dot = value.find('.');
    const auto whole = value.substr(0, dot);
    if (whole.empty() || whole.front() == '-') invalid(name, "expected a nonnegative decimal");
    auto result = parse_integer<std::int64_t>(whole, name);
    std::string_view fraction;
    if (dot != value.npos) {
        fraction = value.substr(dot + 1);
        if (fraction.empty() || fraction.find_first_not_of("0123456789") != value.npos) {
            invalid(name, "expected decimal digits after the point");
        }
    }
    if (fraction.find_first_not_of('0', decimals) != value.npos) {
        invalid(name, "value cannot be represented exactly in the configured units");
    }
    for (unsigned i = 0; i < decimals; ++i) {
        const auto digit = i < fraction.size() ? fraction[i] - '0' : 0;
        if (result > (std::numeric_limits<std::int64_t>::max() - digit) / 10) {
            invalid(name, "fixed-point value out of range");
        }
        result = result * 10 + digit;
    }
    return result;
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

Side parse_side(std::string_view value, bool source) {
    if (value == (source ? "1" : "B")) return Side::Buy;
    if (value == (source ? "2" : "S")) return Side::Sell;
    invalid(source ? "Side" : "side", source ? "expected 1 or 2" : "expected B or S");
}

OrderType parse_order_type(std::string_view value, std::string_view name, bool source) {
    if (source) {
        if (value == "1") return OrderType::Market;
        if (value == "2") return OrderType::Limit;
        if (value == "U" || value == "u") return OrderType::OwnBest;
        invalid(name, "expected 1, 2 or U");
    }
    if (value == "L") return OrderType::Limit;
    if (value == "I") return OrderType::MarketIOC;
    if (value == "U") return OrderType::OwnBest;
    invalid(name, "expected L, I or U");
}

} // namespace

Reader::Reader(const std::filesystem::path& path, Input input)
    : path_(path), file_(path, std::ios::binary), input_(input) {
    if (!file_) throw std::runtime_error(path_.string() + ": cannot open input");
    try {
        read_header();
    } catch (const std::invalid_argument& error) {
        throw std::invalid_argument(location() + error.what());
    }
}

std::string Reader::location() const {
    return path_.string() + ": line " + std::to_string(line_number_ ? line_number_ : 1) + ": ";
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
    const std::string_view line(line_);
    if (line.find('\0') != line.npos || line.find('\r') != line.npos)
        invalid("CSV", "unexpected NUL or carriage return");

    // The common unquoted case needs only a view of each field. Unescape
    // doubled quotes in-place so a quoted, unused column can contain commas.
    for (std::size_t pos = 0;; ++pos) {
        if (pos < line.size() && line[pos] == '"') {
            const auto start = ++pos;
            auto write = start;
            for (;;) {
                if (pos == line.size()) invalid("CSV", "unterminated quoted field");
                const char ch = line[pos++];
                if (ch == '"') {
                    if (pos == line.size() || line[pos] != '"') break;
                    ++pos;
                }
                line_[write++] = ch;
            }
            if (pos < line.size() && line[pos] != ',') invalid("CSV", "characters after closing quote");
            fields_.push_back(line.substr(start, write - start));
        } else {
            const auto comma = line.find(',', pos);
            const auto value = line.substr(pos, comma - pos);
            if (value.find('"') != value.npos) invalid("CSV", "quote inside unquoted field");
            fields_.push_back(value);
            if (comma == line.npos) return;
            pos = comma;
        }
        if (pos == line.size()) return;
    }
}

void Reader::read_header() {
    if (!read_line()) invalid("header", "missing");
    if (line_.starts_with("\xef\xbb\xbf")) line_.erase(0, 3);
    split_line();
    width_ = fields_.size();
    std::unordered_set<std::string_view> headings;
    for (const auto heading : fields_) {
        if (heading.empty()) invalid("header", "empty column name");
        if (!headings.insert(heading).second) {
            invalid("header", "duplicate column " + std::string(heading));
        }
    }

    // Extra feed metadata must not change the interpretation of a complete
    // normalized schema (in particular, the price unit).
    const auto& normalized = input_ == Input::Orders ? order_header : trade_header;
    const bool normalized_complete = std::all_of(normalized.begin(), normalized.end(),
        [&](auto name) { return headings.contains(name); });
    source_format_ = !normalized_complete &&
                     (headings.contains("sequenceNo") || headings.contains("clockAtArrival") ||
                      headings.contains("ApplSeqNum") || headings.contains("TransactTime"));
    const auto optional = [&](std::string_view name) {
        const auto column = std::find(fields_.begin(), fields_.end(), name);
        if (column == fields_.end()) return Column{name};
        return Column{name, static_cast<std::size_t>(column - fields_.begin())};
    };
    const auto required = [&](std::string_view name) {
        auto column = optional(name);
        if (!column.present()) invalid(name, "required header column is missing");
        return column;
    };

    // Only these column bindings depend on the spelling of the CSV headers.
    auto& c = columns_;
    c.sequenceNo = required(source_format_ ? "sequenceNo" : "seq");
    if (source_format_) {
        c.clockAtArrival = required("clockAtArrival");
        c.channelNo = required("channelNo");
        c.ApplSeqNum = required("ApplSeqNum");
        c.TransactTime = required("TransactTime");
        c.SecurityID = optional("SecurityID");
    } else {
        c.time = required("time");
        c.channelNo = optional("channel");
    }

    if (input_ == Input::Orders) {
        if (!source_format_) c.ApplSeqNum = required("id");
        c.Side = required(source_format_ ? "Side" : "side");
        const bool alias = !headings.contains("OrdType") && headings.contains("OrderType");
        c.OrdType = required(source_format_ ? (alias ? "OrderType" : "OrdType") : "type");
        c.Price = required(source_format_ ? "Price" : "price");
        c.OrderQty = required(source_format_ ? "OrderQty" : "qty");
    } else {
        c.ExecType = required(source_format_ ? "ExecType" : "type");
        c.BidApplSeqNum = required(source_format_ ? "BidApplSeqNum" : "buy_id");
        c.OfferApplSeqNum = required(source_format_ ? "OfferApplSeqNum" : "sell_id");
        c.TradePrice = required(source_format_ ? "TradePrice" : "price");
        c.TradeQty = required(source_format_ ? "TradeQty" : "qty");
    }
}

Event Reader::parse() const {
    const auto& c = columns_;
    const auto field = [this](const Column& column) { return fields_[column.index]; };
    const auto sequence = [&](const Column& column) {
        const auto value = parse_integer<Seq>(field(column), column.name);
        if (!value) invalid(column.name, "must be positive");
        return value;
    };
    const auto text = [&](const Column& column) {
        const auto value = field(column);
        if (value.find_first_not_of(" \t\r\n") == value.npos) invalid(column.name, "must not be blank");
        return value;
    };
    const auto metadata = [&](auto& row) {
        row.sequenceNo = sequence(c.sequenceNo);
        if (c.ApplSeqNum.present()) row.ApplSeqNum = sequence(c.ApplSeqNum);
        if (c.channelNo.present()) {
            row.channelNo = parse_integer<Channel>(field(c.channelNo), c.channelNo.name);
        }
        if (!source_format_) {
            row.time = parse_time(field(c.time));
            return;
        }
        const auto raw = field(c.clockAtArrival);
        if (raw.size() != 16) invalid(c.clockAtArrival.name, "expected 16 digits for arrival microseconds");
        row.clockAtArrival = static_cast<std::int64_t>(parse_integer<std::uint64_t>(raw, c.clockAtArrival.name));
        row.TransactTime = text(c.TransactTime);
        if (c.SecurityID.present()) row.SecurityID = text(c.SecurityID);
    };
    const auto quantity = [&](const Column& column) {
        const auto qty = source_format_ ? parse_decimal(field(column), column.name, 0)
                                        : parse_integer<Qty>(field(column), column.name);
        if (qty <= 0) invalid(column.name, "must be positive");
        return qty;
    };
    const auto price = [&](const Column& column) {
        return source_format_ ? parse_decimal(field(column), column.name, 2)
                              : parse_integer<Price>(field(column), column.name);
    };

    if (input_ == Input::Orders) {
        Order order;
        metadata(order);
        order.Side = parse_side(field(c.Side), source_format_);
        order.OrdType = parse_order_type(field(c.OrdType), c.OrdType.name, source_format_);
        order.Price = price(c.Price);
        order.OrderQty = quantity(c.OrderQty);
        if (order.OrdType == OrderType::Limit && order.Price <= 0)
            invalid(c.Price.name, "limit orders require a positive price");
        if (!source_format_ && order.OrdType != OrderType::Limit && order.Price != 0)
            invalid(c.Price.name, "I and U require zero");
        return order;
    }

    Trade trade;
    metadata(trade);
    trade.BidApplSeqNum = parse_integer<OrderId>(field(c.BidApplSeqNum), c.BidApplSeqNum.name);
    trade.OfferApplSeqNum = parse_integer<OrderId>(field(c.OfferApplSeqNum), c.OfferApplSeqNum.name);
    trade.TradePrice = price(c.TradePrice);
    trade.TradeQty = quantity(c.TradeQty);
    if (field(c.ExecType) == (source_format_ ? "F" : "T")) {
        trade.ExecType = ExecutionType::Trade;
        if (!trade.BidApplSeqNum) invalid(c.BidApplSeqNum.name, "a trade requires a buy order");
        if (!trade.OfferApplSeqNum) invalid(c.OfferApplSeqNum.name, "a trade requires a sell order");
        if (trade.TradePrice <= 0) invalid(c.TradePrice.name, "trades require a positive price");
    } else if (field(c.ExecType) == (source_format_ ? "4" : "C")) {
        trade.ExecType = ExecutionType::Cancel;
        if ((trade.BidApplSeqNum == 0) == (trade.OfferApplSeqNum == 0)) {
            invalid(source_format_ ? "BidApplSeqNum/OfferApplSeqNum" : "buy_id/sell_id",
                    "a cancel requires exactly one order ID");
        }
        if (!source_format_ && trade.TradePrice != 0) invalid(c.TradePrice.name, "cancels require zero");
    } else {
        invalid(c.ExecType.name, source_format_ ? "expected F or 4" : "expected T or C");
    }
    return trade;
}

std::optional<Event> Reader::next() {
    if (!read_line()) return std::nullopt;
    try {
        split_line();
        if (fields_.size() != width_) invalid("CSV", "column count does not match the header");
        return parse();
    } catch (const std::invalid_argument& error) {
        throw std::invalid_argument(location() + error.what());
    }
}

} // namespace jq
