#pragma once

#include "jq/events.hpp"

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace jq {

enum class Input { Orders, Trades };

class Reader {
public:
    Reader(const std::filesystem::path& path, Input input);
    // Empty indicates EOF. Invalid rows and I/O failures throw.
    std::optional<Event> next();
    std::string location() const;

private:
    std::filesystem::path path_;
    std::ifstream file_;
    Input input_;
    std::size_t line_number_ = 0;
    std::size_t width_ = 0;
    std::string line_;
    std::vector<std::string_view> fields_;

    // Bind each CSV column once, so row parsing only indexes the line buffer.
    struct Column {
        std::string_view name;
        std::size_t index = std::string_view::npos;
    };
    struct Columns {
        Column sequenceNo, clockAtArrival, ChannelNo, TransactTime, secid, ApplSeqNum;
        Column Side, OrderType, Price, OrderQty;
        Column ExecType, BidApplSeqNum, OfferApplSeqNum, TradePrice, TradeQty, TradeMoney;
    } columns_;

    bool read_line();
    void split_line();
    void read_header();
    Event parse() const;
};

// Single security. Merge two sequenceNo-sorted inputs while retaining one
// lookahead event from each file.
class EventReader {
public:
    EventReader(const std::filesystem::path& orders, const std::filesystem::path& trades);
    const Event* peek() const;
    std::optional<Event> next();
    std::optional<SecurityId> first_trade_secid() const { return first_trade_secid_; }

private:
    Reader orders_;
    Reader trades_;
    std::optional<Event> next_order_;
    std::optional<Event> next_trade_;
    std::optional<Event> next_event_;
    std::optional<SecurityId> first_trade_secid_;
    std::optional<Seq> last_order_sequence_;
    std::optional<Seq> last_trade_sequence_;
    std::optional<Seq> last_sequence_;

    std::optional<Event> read_order();
    std::optional<Event> read_trade();
    void advance();
};

void write_yuan(std::ostream& output, std::int64_t amount_e4);

} // namespace jq
