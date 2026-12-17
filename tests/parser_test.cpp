#include "csv.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {
using namespace jq;
using Path = std::filesystem::path;

void check(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

void write_csv(const Path& path, std::string_view text) {
    std::ofstream file;
    file.exceptions(std::ios::failbit | std::ios::badbit);
    file.open(path, std::ios::binary);
    file << text;
    file.close();
}

void orders(const Path& path) {
    // Reordered columns, BOM, CRLF and no newline after the last order.
    write_csv(path, "\xEF\xBB\xBF"
                    "Side,sequenceNo,SecurityID,Price,OrderQty,OrderType,ApplSeqNum,clockAtArrival,ChannelNo,TransactTime\r\n"
                    "1,42,1,102500,100.00,2,401,1655256600123456,2011,93000120\r\n"
                    "2,43,1,0,200,1,402,1655256600123457,2011,93000121\r\n"
                    "1,44,1,0,300,U,403,1655256600123458,2011,93000122\r\n"
                    "1,45,1,0,300,u,404,1655256600123459,2011,93000123");
    Reader reader(path, Input::Orders);
    const auto limit = std::get<Order>(reader.next().value());
    const auto market = std::get<Order>(reader.next().value());
    check(limit.sequenceNo == 42 && limit.ChannelNo == 2011 &&
          limit.clockAtArrival == 1655256600123456LL && limit.TransactTime == 93000120ULL &&
          limit.SecurityID == 1U, "incorrect numeric order metadata");
    check(limit.Side == Side::Buy && limit.OrderType == OrderType::Limit && limit.ApplSeqNum == 401 &&
          limit.Price == 102500 && limit.OrderQty == 100, "incorrect order ID, side, price or quantity");
    check(market.clockAtArrival == 1655256600123457LL && market.Side == Side::Sell &&
          market.OrderType == OrderType::Market, "incorrect market order or lost microsecond");
    check(std::get<Order>(reader.next().value()).OrderType == OrderType::OwnBest, "uppercase U");
    check(std::get<Order>(reader.next().value()).OrderType == OrderType::OwnBest, "lowercase u");
    check(!reader.next(), "expected EOF after four orders");
}

void trades(const Path& path) {
    write_csv(path, "ChannelNo,TradeQty,TradePrice,ExecType,BidApplSeqNum,TransactTime,OfferApplSeqNum,"
                    "sequenceNo,clockAtArrival,ApplSeqNum,SecurityID\n"
                    "2011,100.00,102900,F,401,20220615093000120,402,51,1655256600123461,405,1\n"
                    "2011,200,0,4,403,20220615093000121,0,52,1655256600123462,408,1\n"
                    "2011,100,0,4,0,20220615093000122,402,53,1655256600123463,409,1\n");
    Reader reader(path, Input::Trades);
    const auto fill = std::get<Trade>(reader.next().value());
    const auto buy = std::get<Trade>(reader.next().value());
    const auto sell = std::get<Trade>(reader.next().value());
    check(fill.sequenceNo == 51 && fill.ChannelNo == 2011 &&
          fill.clockAtArrival == 1655256600123461LL && fill.TransactTime == 20220615093000120ULL &&
          fill.SecurityID == 1U, "incorrect numeric trade metadata");
    check(fill.ExecType == ExecutionType::Trade && fill.ApplSeqNum == 405 && fill.BidApplSeqNum == 401 &&
          fill.OfferApplSeqNum == 402 && fill.TradePrice == 102900 && fill.TradeQty == 100,
          "incorrect trade record number, order references, price or quantity");
    check(buy.ExecType == ExecutionType::Cancel && buy.ApplSeqNum == 408 && buy.BidApplSeqNum == 403 &&
          buy.OfferApplSeqNum == 0 && buy.TradeQty == 200 && buy.TransactTime == 20220615093000121ULL,
          "incorrect bid cancellation");
    check(sell.ExecType == ExecutionType::Cancel && sell.ApplSeqNum == 409 && sell.BidApplSeqNum == 0 &&
          sell.OfferApplSeqNum == 402 && sell.TradeQty == 100, "incorrect offer cancellation");
    check(!reader.next(), "expected EOF after three trade rows");
}

void quoted_fields(const Path& path) {
    write_csv(path, "\"sequenceNo\",clockAtArrival,unused,ChannelNo,ApplSeqNum,TransactTime,Side,Price,OrderQty,OrderType,SecurityID,extra\r\n"
                    "7,1655256600123456,\"other, \"\"metadata\"\"\",2011,301,\"93000123\",1,\"102500\",100,2,1,\r\n");
    Reader reader(path, Input::Orders);
    const auto row = std::get<Order>(reader.next().value());
    check(row.sequenceNo == 7 && row.ChannelNo == 2011 && row.TransactTime == 93000123ULL &&
          row.Price == 102500 && row.OrderQty == 100 && row.SecurityID == 1U, "quoted CSV columns shifted");
}

void precision(const Path& path) {
    // Preserve integer values beyond floating-point precision and all four price digits.
    write_csv(path, "sequenceNo,clockAtArrival,ChannelNo,ApplSeqNum,TransactTime,Side,Price,OrderQty,OrderType,SecurityID,Extra\n"
                    "9007199254740993,9999999999999999,0,9007199254740995,93000123,1,107,1.00,2,300001,ignored\n"
                    "9007199254740994,999999999999999,0,9007199254740996,93000123,1,107,1,2,300001,ignored\n"
                    "9007199254740995,99999999999999999,0,9007199254740997,93000123,1,9223372036854775807,1,2,300001,ignored\n");
    {
        Reader reader(path, Input::Orders);
        const auto order = std::get<Order>(reader.next().value());
        check(order.sequenceNo == 9007199254740993ULL && order.clockAtArrival == 9999999999999999LL &&
              order.ChannelNo == 0 && order.ApplSeqNum == 9007199254740995ULL &&
              order.SecurityID == 300001U && order.TransactTime == 93000123ULL &&
              order.Price == 107 && order.OrderQty == 1, "lost order metadata or price precision");
        const auto short_arrival = std::get<Order>(reader.next().value());
        check(short_arrival.clockAtArrival == 999999999999999LL, "lost short arrival time");
        const auto large_price = std::get<Order>(reader.next().value());
        check(large_price.Price == std::numeric_limits<Price>::max() &&
              large_price.clockAtArrival == 99999999999999999LL, "lost integer price or long arrival time");
    }
    write_csv(path, "sequenceNo,clockAtArrival,ExecType,TradePrice,TradeQty,BidApplSeqNum,OfferApplSeqNum,"
                    "TransactTime,ApplSeqNum,ChannelNo,SecurityID\n"
                    "51,1655256600123461,F,102907,100,9007199254740995,9007199254740997,"
                    "18446744073709551615,9007199254740999,4294967295,4294967295\n");
    Reader reader(path, Input::Trades);
    const auto trade = std::get<Trade>(reader.next().value());
    check(trade.ApplSeqNum == 9007199254740999ULL && trade.BidApplSeqNum == 9007199254740995ULL &&
          trade.OfferApplSeqNum == 9007199254740997ULL && trade.ChannelNo == 4294967295U &&
          trade.SecurityID == std::numeric_limits<SecurityId>::max() &&
          trade.TransactTime == std::numeric_limits<std::uint64_t>::max() && trade.TradePrice == 102907,
          "lost trade metadata or price precision");
}

void rejects(const Path& path, Input kind, const std::string& text,
             int expected_line, std::string_view field) {
    write_csv(path, text);
    try {
        Reader reader(path, kind);
        while (reader.next()) {}
    } catch (const std::invalid_argument& error) {
        std::string_view message = error.what();
        auto number = std::to_string(expected_line);
        auto prefix = path.string() + ": line " + number + ": " + std::string(field) + ":";
        if (message.starts_with(prefix)) return;
        throw std::runtime_error("expected line " + number + " and " + std::string(field) +
                                 " in diagnostic: " + error.what());
    }
    throw std::runtime_error("invalid CSV accepted: " + text);
}

void malformed_csv(const Path& path) {
    const std::string header =
        "sequenceNo,clockAtArrival,ChannelNo,ApplSeqNum,TransactTime,Side,OrderType,Price,OrderQty,SecurityID";
    const std::string row = "7,1655256600123456,2011,103,93000120,1,2,102500,100,1";
    rejects(path, Input::Orders, "", 1, "header");
    rejects(path, Input::Orders, header + ",Side\n", 1, "header");
    rejects(path, Input::Orders, header + ",\n", 1, "header");
    rejects(path, Input::Orders, header + "\n" + row + ",extra\n", 2, "CSV");
    rejects(path, Input::Orders, header + "\n" + row + "\n8,1655256600123457\n", 3, "CSV");
    for (const auto* invalid : {"\"unfinished", "\"closed\"x", "stray\""}) {
        rejects(path, Input::Orders, header + ",Extra\n" + row + "," + invalid + "\n", 2, "CSV");
    }
}

using Fields = std::vector<std::pair<std::string_view, std::string_view>>;

// Change one column in an otherwise valid fixture so the diagnostic must identify that column.
std::string fixture(const Fields& fields, std::string_view target, std::string_view replacement,
                    bool omit_column = false) {
    std::string header, row;
    bool found = false;
    for (auto [name, value] : fields) {
        if (name == target) {
            found = true;
            if (omit_column) continue;
            value = replacement;
        }
        if (!header.empty()) {
            header += ',';
            row += ',';
        }
        header += name;
        row += value;
    }
    check(found, "unknown column in test fixture");
    return header + '\n' + row + '\n';
}

void malformed_fields(const Path& path) {
    for (const auto input : {Input::Orders, Input::Trades}) {
        Fields fields{{"sequenceNo", "7"}, {"clockAtArrival", "1655256600123456"},
                      {"ChannelNo", "2011"}, {"ApplSeqNum", "103"},
                      {"TransactTime", "20220615093000120"}, {"SecurityID", "1"}};
        if (input == Input::Orders) {
            fields.insert(fields.end(), {{"Side", "1"}, {"OrderType", "2"},
                                         {"Price", "102500"}, {"OrderQty", "100"}});
        } else {
            fields.insert(fields.end(), {{"ExecType", "F"}, {"TradePrice", "102500"}, {"TradeQty", "100"},
                                         {"BidApplSeqNum", "101"}, {"OfferApplSeqNum", "102"}});
        }
        const auto bad = [&](std::string_view name, std::string_view value) {
            rejects(path, input, fixture(fields, name, value), 2, name);
        };
        for (const auto& column : fields) {
            const auto name = column.first;
            rejects(path, input, fixture(fields, name, "", true), 1, name);
            bad(name, "");
        }
        bad("sequenceNo", "0");
        bad("sequenceNo", "18446744073709551616");
        bad("clockAtArrival", "-1");
        bad("clockAtArrival", "9223372036854775808");
        bad("clockAtArrival", "165525660012345X");
        bad("ChannelNo", "-1");
        bad("ChannelNo", "4294967296");
        bad("ApplSeqNum", "0");
        bad("ApplSeqNum", "x");
        bad("TransactTime", " \t ");
        bad("TransactTime", "-1");
        bad("TransactTime", "18446744073709551616");
        bad("TransactTime", "09:30:00.120");
        bad("TransactTime", "20220615093000120.0");
        bad("SecurityID", "  ");
        bad("SecurityID", "-1");
        bad("SecurityID", "4294967296");
        bad("SecurityID", "00000X");
        bad("SecurityID", "1.0");

        const auto price = input == Input::Orders ? "Price" : "TradePrice";
        const auto qty = input == Input::Orders ? "OrderQty" : "TradeQty";
        bad(price, "9223372036854775808");
        bad(price, "10.25");
        bad(price, "102500.0");
        bad(price, "-1");
        bad(price, "0");
        bad(qty, "9223372036854775808");
        bad(qty, "100.5");
        bad(qty, "0");
        bad(qty, "-100");
        if (input == Input::Orders) {
            bad("Side", "3");
            bad("OrderType", "X");
        } else {
            bad("ExecType", "X");
            bad("BidApplSeqNum", "0");
            bad("OfferApplSeqNum", "0");
            // A cancellation must identify exactly one original order.
            rejects(path, input, fixture(fields, "ExecType", "4"), 2, "BidApplSeqNum/OfferApplSeqNum");
            for (auto& [name, value] : fields) {
                if (name == "BidApplSeqNum" || name == "OfferApplSeqNum") value = "0";
            }
            rejects(path, input, fixture(fields, "ExecType", "4"), 2, "BidApplSeqNum/OfferApplSeqNum");
        }
    }
}
} // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected a writable test directory");
        std::filesystem::create_directories(argv[1]);
        auto path = Path(argv[1]) / "parser_fixture.csv";
        orders(path);
        trades(path);
        precision(path);
        quoted_fields(path);
        malformed_csv(path);
        malformed_fields(path);
        std::filesystem::remove(path);
    } catch (const std::exception& error) {
        std::cerr << "parser test failed: " << error.what() << '\n';
        return 1;
    }
}
