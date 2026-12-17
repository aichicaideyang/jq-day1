#include "csv.hpp"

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
                    "Side,sequenceNo,SecurityID,Price,OrderQty,OrderType,ApplSeqNum,clockAtArrival,channelNo,TransactTime\r\n"
                    "1,42,000001,10.2500,100.00,2,401,1655256600123456,2011,09:30:00.120\r\n"
                    "2,43,000001,0,200,1,402,1655256600123457,2011,09:30:00.121\r\n"
                    "1,44,000001,0,300,U,403,1655256600123458,2011,09:30:00.122\r\n"
                    "1,45,000001,0,300,u,404,1655256600123459,2011,09:30:00.123");
    Reader reader(path, Input::Orders);
    const auto limit = std::get<Order>(reader.next().value());
    const auto market = std::get<Order>(reader.next().value());
    check(limit.sequenceNo == 42 && limit.channelNo == 2011 &&
          limit.clockAtArrival == 1655256600123456LL && limit.TransactTime == "09:30:00.120" &&
          limit.SecurityID == "000001", "incorrect order metadata or lost leading zero");
    check(limit.Side == Side::Buy && limit.OrdType == OrderType::Limit && limit.ApplSeqNum == 401 &&
          limit.Price == 102500 && limit.OrderQty == 100, "incorrect order ID, side, price or quantity");
    check(market.clockAtArrival == 1655256600123457LL && market.Side == Side::Sell &&
          market.OrdType == OrderType::Market, "incorrect market order or lost microsecond");
    check(std::get<Order>(reader.next().value()).OrdType == OrderType::OwnBest, "uppercase U");
    check(std::get<Order>(reader.next().value()).OrdType == OrderType::OwnBest, "lowercase u");
    check(!reader.next(), "expected EOF after four orders");
}

void trades(const Path& path) {
    write_csv(path, "channelNo,TradeQty,TradePrice,ExecType,BidApplSeqNum,TransactTime,OfferApplSeqNum,"
                    "sequenceNo,clockAtArrival,ApplSeqNum,SecurityID\n"
                    "2011,100.00,10.2900,F,401,20220615093000120,402,51,1655256600123461,405,000001\n"
                    "2011,200,0,4,403,20220615093000121,0,52,1655256600123462,408,000001\n"
                    "2011,100,0,4,0,20220615093000122,402,53,1655256600123463,409,000001\n");
    Reader reader(path, Input::Trades);
    const auto fill = std::get<Trade>(reader.next().value());
    const auto buy = std::get<Trade>(reader.next().value());
    const auto sell = std::get<Trade>(reader.next().value());
    // Read later rows before checking the first timestamp to catch reused line buffers.
    check(fill.sequenceNo == 51 && fill.channelNo == 2011 &&
          fill.clockAtArrival == 1655256600123461LL && fill.TransactTime == "20220615093000120" &&
          fill.SecurityID == "000001", "incorrect trade metadata");
    check(fill.ExecType == ExecutionType::Trade && fill.ApplSeqNum == 405 && fill.BidApplSeqNum == 401 &&
          fill.OfferApplSeqNum == 402 && fill.TradePrice == 102900 && fill.TradeQty == 100,
          "incorrect trade record number, order references, price or quantity");
    check(buy.ExecType == ExecutionType::Cancel && buy.ApplSeqNum == 408 && buy.BidApplSeqNum == 403 &&
          buy.OfferApplSeqNum == 0 && buy.TradeQty == 200 && buy.TransactTime == "20220615093000121",
          "incorrect bid cancellation");
    check(sell.ExecType == ExecutionType::Cancel && sell.ApplSeqNum == 409 && sell.BidApplSeqNum == 0 &&
          sell.OfferApplSeqNum == 402 && sell.TradeQty == 100, "incorrect offer cancellation");
    check(!reader.next(), "expected EOF after three trade rows");
}

void quoted_fields(const Path& path) {
    write_csv(path, "\"sequenceNo\",clockAtArrival,unused,channelNo,ApplSeqNum,TransactTime,Side,Price,OrderQty,OrdType,extra\r\n"
                    "7,1655256600123456,\"other, \"\"metadata\"\"\",2011,301,\"09:30:00,123\",1,\"10.2500\",100,2,\r\n");
    Reader reader(path, Input::Orders);
    const auto row = std::get<Order>(reader.next().value());
    check(row.sequenceNo == 7 && row.channelNo == 2011 && row.TransactTime == "09:30:00,123" &&
          row.Price == 102500 && row.OrderQty == 100, "quoted CSV columns shifted");
}

void precision(const Path& path) {
    // Large IDs and all four price decimals must survive a round trip through CSV.
    write_csv(path, "sequenceNo,clockAtArrival,channelNo,ApplSeqNum,TransactTime,Side,Price,OrderQty,OrdType,Extra\n"
                    "9007199254740993,9999999999999999,0,9007199254740995,093000123,1,0.0107,1.00,2,ignored\n"
                    "9007199254740994,9999999999999999,0,9007199254740996,093000123,1,107,1,2,ignored\n"
                    "9007199254740995,999999999999999,0,9007199254740997,093000123,1,922337203685477.5807,1,2,ignored\n"
                    "9007199254740996,99999999999999999,0,9007199254740998,093000123,1,9223372036854775807,1,2,ignored\n");
    {
        Reader reader(path, Input::Orders);
        const auto order = std::get<Order>(reader.next().value());
        check(order.sequenceNo == 9007199254740993ULL && order.clockAtArrival == 9999999999999999LL &&
              order.channelNo == 0 && order.ApplSeqNum == 9007199254740995ULL &&
              order.SecurityID.empty() && order.TransactTime == "093000123" &&
              order.Price == 107 && order.OrderQty == 1, "lost order metadata or price precision");
        check(std::get<Order>(reader.next().value()).Price == order.Price,
              "integer and decimal prices decoded differently");
        const auto decimal = std::get<Order>(reader.next().value());
        const auto raw = std::get<Order>(reader.next().value());
        check(decimal.Price == std::numeric_limits<Price>::max() &&
              decimal.clockAtArrival == 999999999999999LL, "lost decimal price or short arrival time");
        check(raw.Price == std::numeric_limits<Price>::max() &&
              raw.clockAtArrival == 99999999999999999LL, "lost integer price or long arrival time");
    }
    write_csv(path, "sequenceNo,clockAtArrival,ExecType,TradePrice,TradeQty,BidApplSeqNum,OfferApplSeqNum,"
                    "TransactTime,ApplSeqNum,channelNo\n"
                    "51,1655256600123461,F,10.29,100,9007199254740995,9007199254740997,"
                    "09:30:00.123456,9007199254740999,4294967295\n");
    Reader reader(path, Input::Trades);
    const auto trade = std::get<Trade>(reader.next().value());
    check(trade.ApplSeqNum == 9007199254740999ULL && trade.BidApplSeqNum == 9007199254740995ULL &&
          trade.OfferApplSeqNum == 9007199254740997ULL && trade.channelNo == 4294967295U &&
          trade.SecurityID.empty() && trade.TransactTime == "09:30:00.123456" && trade.TradePrice == 102900,
          "lost trade metadata or failed to scale a shorter decimal price");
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
        "sequenceNo,clockAtArrival,channelNo,ApplSeqNum,TransactTime,Side,OrdType,Price,OrderQty";
    const std::string row = "7,1655256600123456,2011,103,093000120,1,2,10.25,100";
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
                      {"channelNo", "2011"}, {"ApplSeqNum", "103"},
                      {"TransactTime", "20220615093000120"}, {"SecurityID", "000001"}};
        if (input == Input::Orders) {
            fields.insert(fields.end(), {{"Side", "1"}, {"OrdType", "2"},
                                         {"Price", "10.25"}, {"OrderQty", "100"}});
        } else {
            fields.insert(fields.end(), {{"ExecType", "F"}, {"TradePrice", "10.25"}, {"TradeQty", "100"},
                                         {"BidApplSeqNum", "101"}, {"OfferApplSeqNum", "102"}});
        }
        const auto bad = [&](std::string_view name, std::string_view value) {
            rejects(path, input, fixture(fields, name, value), 2, name);
        };
        for (const auto& column : fields) {
            const auto name = column.first;
            if (name != "SecurityID") rejects(path, input, fixture(fields, name, "", true), 1, name);
            bad(name, "");
        }
        bad("sequenceNo", "0");
        bad("sequenceNo", "18446744073709551616");
        bad("clockAtArrival", "-1");
        bad("clockAtArrival", "9223372036854775808");
        bad("clockAtArrival", "165525660012345X");
        bad("channelNo", "-1");
        bad("channelNo", "4294967296");
        bad("ApplSeqNum", "0");
        bad("ApplSeqNum", "x");
        bad("TransactTime", " \t ");
        bad("SecurityID", "  ");

        const auto price = input == Input::Orders ? "Price" : "TradePrice";
        const auto qty = input == Input::Orders ? "OrderQty" : "TradeQty";
        bad(price, "922337203685477.5808");
        bad(price, "9223372036854775808");
        bad(price, "10.25001");
        bad(price, "-1");
        bad(price, "-0.0001");
        bad(price, "0");
        bad(qty, "9223372036854775808");
        bad(qty, "100.5");
        bad(qty, "0");
        bad(qty, "-100");
        if (input == Input::Orders) {
            bad("Side", "3");
            bad("OrdType", "X");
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
