#pragma once

#include "jq/events.hpp"

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <optional>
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
    // Source widths for restoring leading zeros when exporting the current event.
    std::size_t security_id_width() const;
    std::size_t transact_time_width() const;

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
        bool present() const { return index != std::string_view::npos; }
    };
    struct Columns {
        Column sequenceNo, clockAtArrival, channelNo, TransactTime, SecurityID, ApplSeqNum;
        Column Side, OrdType, Price, OrderQty;
        Column ExecType, BidApplSeqNum, OfferApplSeqNum, TradePrice, TradeQty;
    } columns_;

    bool read_line();
    void split_line();
    void read_header();
    Event parse() const;
};

} // namespace jq
