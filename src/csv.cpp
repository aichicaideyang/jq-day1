#include "jq/csv.hpp"

#include <charconv>
#include <stdexcept>
#include <system_error>
#include <unordered_map>
#include <utility>

namespace jq {
namespace {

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

Qty parse_quantity(std::string_view value, std::string_view name) {
    const auto dot = value.find('.');
    if (dot != value.npos) {
        const auto fraction = value.substr(dot + 1);
        if (fraction.empty() || fraction.find_first_not_of('0') != fraction.npos) {
            invalid(name, "expected a whole number of shares");
        }
    }
    const auto qty = parse_integer<Qty>(value.substr(0, dot), name);
    if (qty <= 0) invalid(name, "must be positive");
    return qty;
}

Price parse_price(std::string_view value, std::string_view name) {
    const auto raw = parse_integer<Price>(value, name);
    if (raw < 0) invalid(name, "expected a nonnegative price");
    return raw;
}

Side parse_side(std::string_view value) {
    if (value == "1") return Side::Buy;
    if (value == "2") return Side::Sell;
    invalid("Side", "expected 1 or 2");
}

OrderType parse_order_type(std::string_view value, std::string_view name) {
    if (value == "1") return OrderType::Market;
    if (value == "2") return OrderType::Limit;
    if (value == "U" || value == "u") return OrderType::OwnBest;
    invalid(name, "expected 1, 2 or U");
}

Seq sequence_of(const Event& event) {
    return std::visit([](const auto& message) { return message.sequenceNo; }, event);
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
    fields_.reserve(width_);
    std::unordered_map<std::string_view, std::size_t> headings;
    headings.reserve(width_);
    for (std::size_t i = 0; i < width_; ++i) {
        const auto name = fields_[i];
        if (name.empty()) invalid("header", "empty column name");
        if (!headings.emplace(name, i).second) invalid("header", "duplicate column " + std::string(name));
    }

    const auto required = [&](std::string_view name) {
        const auto it = headings.find(name);
        if (it == headings.end()) invalid(name, "required header column is missing");
        return Column{name, it->second};
    };

    auto& c = columns_;
    c.sequenceNo = required("sequenceNo");
    c.clockAtArrival = required("clockAtArrival");
    c.ChannelNo = required("ChannelNo");
    c.ApplSeqNum = required("ApplSeqNum");
    c.TransactTime = required("TransactTime");
    c.secid = required("secid");
    if (input_ == Input::Orders) {
        c.Side = required("Side");
        c.OrderType = required("OrderType");
        c.Price = required("Price");
        c.OrderQty = required("OrderQty");
    } else {
        c.ExecType = required("ExecType");
        c.BidApplSeqNum = required("BidApplSeqNum");
        c.OfferApplSeqNum = required("OfferApplSeqNum");
        c.TradePrice = required("TradePrice");
        c.TradeQty = required("TradeQty");
        c.TradeMoney = required("TradeMoney");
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
    const auto metadata = [&](auto& row) {
        row.sequenceNo = sequence(c.sequenceNo);
        row.ApplSeqNum = sequence(c.ApplSeqNum);
        row.ChannelNo = parse_integer<Channel>(field(c.ChannelNo), c.ChannelNo.name);
        row.clockAtArrival = parse_integer<std::int64_t>(field(c.clockAtArrival), c.clockAtArrival.name);
        if (row.clockAtArrival < 0) invalid(c.clockAtArrival.name, "must be nonnegative");
        row.TransactTime = parse_integer<std::uint64_t>(field(c.TransactTime), c.TransactTime.name);
        row.secid = parse_integer<SecurityId>(field(c.secid), c.secid.name);
    };
    if (input_ == Input::Orders) {
        Order order;
        metadata(order);
        order.Side = parse_side(field(c.Side));
        order.OrderType = parse_order_type(field(c.OrderType), c.OrderType.name);
        order.Price = parse_price(field(c.Price), c.Price.name);
        order.OrderQty = parse_quantity(field(c.OrderQty), c.OrderQty.name);
        if (order.OrderType == OrderType::Limit && order.Price <= 0)
            invalid(c.Price.name, "limit orders require a positive price");
        return order;
    }

    Trade trade;
    metadata(trade);
    trade.BidApplSeqNum = parse_integer<OrderId>(field(c.BidApplSeqNum), c.BidApplSeqNum.name);
    trade.OfferApplSeqNum = parse_integer<OrderId>(field(c.OfferApplSeqNum), c.OfferApplSeqNum.name);
    trade.TradePrice = parse_price(field(c.TradePrice), c.TradePrice.name);
    trade.TradeQty = parse_quantity(field(c.TradeQty), c.TradeQty.name);
    trade.TradeMoney = parse_integer<std::int64_t>(field(c.TradeMoney), c.TradeMoney.name);
    if (trade.TradeMoney < 0) invalid(c.TradeMoney.name, "expected a nonnegative amount");
    if (field(c.ExecType) == "F") {
        trade.ExecType = ExecutionType::Trade;
        if (!trade.BidApplSeqNum) invalid(c.BidApplSeqNum.name, "a trade requires a buy order");
        if (!trade.OfferApplSeqNum) invalid(c.OfferApplSeqNum.name, "a trade requires a sell order");
        if (trade.TradePrice <= 0) invalid(c.TradePrice.name, "trades require a positive price");
    } else if (field(c.ExecType) == "4") {
        trade.ExecType = ExecutionType::Cancel;
        if ((trade.BidApplSeqNum == 0) == (trade.OfferApplSeqNum == 0)) {
            invalid("BidApplSeqNum/OfferApplSeqNum",
                    "a cancel requires exactly one order ID");
        }
    } else {
        invalid(c.ExecType.name, "expected F or 4");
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

EventReader::EventReader(const std::filesystem::path& orders,
                         const std::filesystem::path& trades)
    : orders_(orders, Input::Orders), trades_(trades, Input::Trades) {
    next_order_ = read_order();
    next_trade_ = read_trade();
    advance();
}

std::optional<Event> EventReader::read_order() {
    auto event = orders_.next();
    if (!event) return std::nullopt;

    const auto sequence = sequence_of(*event);
    if (last_order_sequence_ && sequence <= *last_order_sequence_) {
        throw std::invalid_argument(
            orders_.location() + "sequenceNo must be strictly increasing");
    }
    last_order_sequence_ = sequence;
    return event;
}

std::optional<Event> EventReader::read_trade() {
    auto event = trades_.next();
    if (!event) return std::nullopt;

    const auto sequence = sequence_of(*event);
    if (last_trade_sequence_ && sequence <= *last_trade_sequence_) {
        throw std::invalid_argument(
            trades_.location() + "sequenceNo must be strictly increasing");
    }
    last_trade_sequence_ = sequence;
    if (!first_trade_secid_)
        first_trade_secid_ = std::get<Trade>(*event).secid;
    return event;
}

void EventReader::advance() {
    if (next_event_) return;
    if (!next_order_ && !next_trade_) return;

    const bool take_order =
        next_order_ && (!next_trade_ ||
                        sequence_of(*next_order_) < sequence_of(*next_trade_));
    if (next_order_ && next_trade_ &&
        sequence_of(*next_order_) == sequence_of(*next_trade_)) {
        throw std::invalid_argument(
            "duplicate sequenceNo: " +
            std::to_string(sequence_of(*next_order_)));
    }

    if (take_order) {
        next_event_ = std::move(next_order_);
        next_order_ = read_order();
    } else {
        next_event_ = std::move(next_trade_);
        next_trade_ = read_trade();
    }

    const auto sequence = sequence_of(*next_event_);
    if (last_sequence_ && sequence <= *last_sequence_) {
        throw std::invalid_argument(
            "duplicate sequenceNo: " + std::to_string(sequence));
    }
    last_sequence_ = sequence;
}

const Event* EventReader::peek() const {
    return next_event_ ? &*next_event_ : nullptr;
}

std::optional<Event> EventReader::next() {
    if (!next_event_) return std::nullopt;
    auto event = std::move(*next_event_);
    next_event_.reset();
    advance();
    return event;
}

void write_yuan(std::ostream& output, std::int64_t amount_e4) {
    constexpr auto units_per_cent = price_units_per_yuan / 100;
    auto cents = amount_e4 / units_per_cent;
    if (amount_e4 % units_per_cent >= units_per_cent / 2) ++cents;
    const auto fraction = cents % 100;
    output << cents / 100 << '.';
    if (fraction < 10) output << '0';
    output << fraction;
}

} // namespace jq
