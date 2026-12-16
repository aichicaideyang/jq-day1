#include "csv.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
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
    // A UTF-8 BOM, reordered columns, CRLF and an unterminated final line.
    write_csv(path, "\xEF\xBB\xBF" "channel,qty,time,price,type,seq,side,id\r\n"
                    "2011,300,09:30:01.234,1000,L,17,B,101\r\n"
                    "2011,200,09:30:01.235,0,I,18,S,102\r\n"
                    "2011,100,09:31:00.000,0,U,20,B,103");
    Reader reader(path, Input::Orders);
    const auto limit = std::get<Order>(reader.next().value());
    const auto market = std::get<Order>(reader.next().value());
    const auto own = std::get<Order>(reader.next().value());
    check(!reader.next(), "expected EOF after third order");
    check(limit.sequenceNo == 17 && limit.channelNo == 2011 && limit.time == 34201234 &&
          limit.clockAtArrival == 0 && limit.TransactTime.empty() && limit.SecurityID.empty(),
          "incorrect sequence, channel or milliseconds");
    check(limit.OrdType == OrderType::Limit && limit.Side == Side::Buy &&
          limit.ApplSeqNum == 101 && limit.Price == 1000 && limit.OrderQty == 300,
          "incorrect limit order");
    check(market.Side == Side::Sell && market.OrdType == OrderType::MarketIOC &&
          market.Price == 0 && market.ApplSeqNum == 102, "incorrect market IOC");
    check(own.OrdType == OrderType::OwnBest, "incorrect own best");
}

void trades(const Path& path) {
    write_csv(path, "time,seq,sell_id,buy_id,type,qty,price\n"
                    "09:30:00.000,21,102,101,T,100,1000\n"
                    "09:30:00.300,23,0,101,C,200,0\n"
                    "09:30:00.301,25,102,0,C,400,0\n");
    Reader reader(path, Input::Trades);
    const auto fill = std::get<Trade>(reader.next().value());
    check(fill.channelNo == 0 && fill.ApplSeqNum == 0 && fill.clockAtArrival == 0 &&
          fill.sequenceNo == 21 && fill.time == 34200000 &&
          fill.ExecType == ExecutionType::Trade && fill.BidApplSeqNum == 101 &&
          fill.OfferApplSeqNum == 102 && fill.TradePrice == 1000 && fill.TradeQty == 100,
          "incorrect fill or absent metadata");
    const auto buy = std::get<Trade>(reader.next().value());
    const auto sell = std::get<Trade>(reader.next().value());
    check(buy.ExecType == ExecutionType::Cancel && buy.BidApplSeqNum == 101 &&
          buy.OfferApplSeqNum == 0 && buy.TradeQty == 200, "incorrect buy cancel");
    check(sell.ExecType == ExecutionType::Cancel && sell.BidApplSeqNum == 0 &&
          sell.OfferApplSeqNum == 102 && sell.TradeQty == 400, "incorrect sell cancel");
    check(!reader.next(), "expected EOF after third trade");
}

void normalized_with_metadata(const Path& path) {
    write_csv(path, "seq,time,id,side,type,price,qty,sequenceNo,clockAtArrival\n"
                    "17,09:30:00.000,401,B,L,1025,100,42,1655256600123456\n");
    Reader reader(path, Input::Orders);
    const auto order = std::get<Order>(reader.next().value());
    check(order.sequenceNo == 17 && order.time == 34200000 && order.clockAtArrival == 0 &&
          order.Price == 1025, "extra feed columns changed the normalized sequence, time or price unit");
}

void sze_orders(const Path& path) {
    write_csv(path, "Side,sequenceNo,SecurityID,Price,OrderQty,OrderType,ApplSeqNum,clockAtArrival,channelNo,TransactTime\n"
                    "1,42,000001,10.2500,100.00,2,401,1655256600123456,2011,09:30:00.120\n"
                    "2,43,000001,0,200,1,402,1655256600123457,2011,09:30:00.121\n"
                    "1,44,000001,0,300,U,403,1655256600123458,2011,09:30:00.122\n"
                    "1,45,000001,0,300,u,404,1655256600123459,2011,09:30:00.123\n");
    Reader reader(path, Input::Orders);
    const auto limit = std::get<Order>(reader.next().value());
    const auto market = std::get<Order>(reader.next().value());
    check(limit.sequenceNo == 42 && limit.channelNo == 2011 && limit.time == 0 &&
          limit.clockAtArrival == 1655256600123456LL && limit.TransactTime == "09:30:00.120" &&
          limit.SecurityID == "000001", "incorrect order metadata or lost leading zero");
    check(limit.Side == Side::Buy && limit.OrdType == OrderType::Limit && limit.ApplSeqNum == 401 &&
          limit.Price == 1025 && limit.OrderQty == 100, "incorrect order ID, side, price or quantity");
    check(market.clockAtArrival == 1655256600123457LL && market.Side == Side::Sell &&
          market.OrdType == OrderType::Market, "incorrect market order or lost microsecond");
    check(std::get<Order>(reader.next().value()).OrdType == OrderType::OwnBest, "uppercase U");
    check(std::get<Order>(reader.next().value()).OrdType == OrderType::OwnBest, "lowercase u");
}

void sze_trades(const Path& path) {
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
    check(fill.sequenceNo == 51 && fill.channelNo == 2011 && fill.time == 0 &&
          fill.clockAtArrival == 1655256600123461LL && fill.TransactTime == "20220615093000120" &&
          fill.SecurityID == "000001", "incorrect trade metadata");
    check(fill.ExecType == ExecutionType::Trade && fill.ApplSeqNum == 405 && fill.BidApplSeqNum == 401 &&
          fill.OfferApplSeqNum == 402 && fill.TradePrice == 1029 && fill.TradeQty == 100,
          "incorrect trade record number, order references, price or quantity");
    check(buy.ExecType == ExecutionType::Cancel && buy.ApplSeqNum == 408 && buy.BidApplSeqNum == 403 &&
          buy.OfferApplSeqNum == 0 && buy.TradeQty == 200 && buy.TransactTime == "20220615093000121",
          "incorrect bid cancellation");
    check(sell.ExecType == ExecutionType::Cancel && sell.ApplSeqNum == 409 && sell.BidApplSeqNum == 0 &&
          sell.OfferApplSeqNum == 402 && sell.TradeQty == 100, "incorrect offer cancellation");
}

void quoted_fields(const Path& path) {
    write_csv(path, "\"sequenceNo\",clockAtArrival,unused,channelNo,ApplSeqNum,TransactTime,Side,Price,OrderQty,OrdType,extra\r\n"
                    "7,1655256600123456,\"other, \"\"metadata\"\"\",2011,301,\"09:30:00,123\",1,\"10.2500\",100,2,\r\n");
    Reader reader(path, Input::Orders);
    const auto row = std::get<Order>(reader.next().value());
    check(row.sequenceNo == 7 && row.channelNo == 2011 && row.TransactTime == "09:30:00,123" &&
          row.Price == 1025 && row.OrderQty == 100, "quoted CSV columns shifted");
}

void sze_precision(const Path& path) {
    // IDs above 2^53 and exact cent values must survive without a floating-point round-trip.
    write_csv(path, "sequenceNo,clockAtArrival,channelNo,ApplSeqNum,TransactTime,Side,Price,OrderQty,OrdType,Extra\n"
                    "9007199254740993,9999999999999999,0,9007199254740995,093000123,1,0.0100,1.00,2,ignored\n");
    {
        Reader reader(path, Input::Orders);
        const auto order = std::get<Order>(reader.next().value());
        check(order.sequenceNo == 9007199254740993ULL && order.clockAtArrival == 9999999999999999LL &&
              order.channelNo == 0 && order.ApplSeqNum == 9007199254740995ULL &&
              order.SecurityID.empty() && order.TransactTime == "093000123" &&
              order.Price == 1 && order.OrderQty == 1, "lost order metadata or cent precision");
    }
    write_csv(path, "sequenceNo,clockAtArrival,ExecType,TradePrice,TradeQty,BidApplSeqNum,OfferApplSeqNum,"
                    "TransactTime,ApplSeqNum,channelNo\n"
                    "51,1655256600123461,F,10.29,100,9007199254740995,9007199254740997,"
                    "09:30:00.123456,9007199254740999,4294967295\n");
    Reader reader(path, Input::Trades);
    const auto trade = std::get<Trade>(reader.next().value());
    check(trade.ApplSeqNum == 9007199254740999ULL && trade.BidApplSeqNum == 9007199254740995ULL &&
          trade.OfferApplSeqNum == 9007199254740997ULL && trade.channelNo == 4294967295U &&
          trade.SecurityID.empty() && trade.TransactTime == "09:30:00.123456",
          "lost trade record number, order references, channel or transaction time");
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

void malformed(const Path& path) {
    const std::string order = "seq,time,id,side,type,price,qty\n";
    const std::string trade = "seq,time,type,buy_id,sell_id,price,qty\n";
    rejects(path, Input::Orders, "seq,time,id,side,type,price\n", 1, "qty");
    rejects(path, Input::Trades, "seq,time,type,buy_id,price,qty\n", 1, "sell_id");
    rejects(path, Input::Orders, "seq,time,id,side,type,price,qty,id\n", 1, "header");
    rejects(path, Input::Orders, "seq,time,id,side,type,price,qty,channel\n"
                                 "1,09:30:00.000,101,B,L,1000,100,foo\n", 2, "channel");
    rejects(path, Input::Orders, order + "1,09:30:00.000,101,B,L,1000,100\n"
                                         "2,09:30:00.000,102,B,L,1000,0\n", 3, "qty");

    struct Case { const char* row; const char* field; };
    const Case bad_orders[] = {
        {"1,09:30:00.000,101,B,L,1000", "CSV"},
        {"1,09:30:00.000,101,\"B,L,1000,100", "CSV"},
        {"1,09:30:00.000,101,\"B\"x,L,1000,100", "CSV"},
        {"1,09:30:00.000,101,B\",L,1000,100", "CSV"},
        {"0,09:30:00.000,101,B,L,1000,100", "seq"},
        {"1,09:30:00.000,0,B,L,1000,100", "id"},
        {"1,09:30:00.000,101,X,L,1000,100", "side"},
        {"1,09:30:00.000,101,B,X,1000,100", "type"},
        {"1,09:30:00.000,101,B,L,10.00,100", "price"},
        {"1,09:30:00.000,101,B,L,0,100", "price"},
        {"1,09:30:00.000,101,B,I,1000,100", "price"},
        {"1,09:30:00.000,101,B,L,1000,-1", "qty"},
        {"1,09:30:00.000,101,B,L,1000,9223372036854775808", "qty"},
        {"1,09:60:00.000,101,B,L,1000,100", "time"},
        {"1,09:30:00.00,101,B,L,1000,100", "time"},
    };
    for (auto test : bad_orders) rejects(path, Input::Orders, order + test.row, 2, test.field);
    const Case bad_trades[] = {
        {"3,09:30:00.000,X,101,102,1000,100", "type"},
        {"3,09:30:00.000,T,0,102,1000,100", "buy_id"},
        {"3,09:30:00.000,T,101,0,1000,100", "sell_id"},
        {"3,09:30:00.000,T,101,102,0,100", "price"},
        {"3,09:30:00.000,C,101,102,0,100", "buy_id/sell_id"},
        {"3,09:30:00.000,C,0,0,0,100", "buy_id/sell_id"},
        {"3,09:30:00.000,C,101,0,1000,100", "price"},
    };
    for (auto test : bad_trades) rejects(path, Input::Trades, trade + test.row, 2, test.field);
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

void malformed_sze(const Path& path) {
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
        bad("clockAtArrival", "165525660012345");
        bad("clockAtArrival", "16552566001234567");
        bad("clockAtArrival", "165525660012345X");
        bad("channelNo", "-1");
        bad("channelNo", "4294967296");
        bad("ApplSeqNum", "0");
        bad("ApplSeqNum", "x");
        bad("TransactTime", " \t ");
        bad("SecurityID", "  ");

        if (input == Input::Orders) {
            bad("Side", "3");
            bad("OrdType", "X");
            bad("Price", "92233720368547758.08");
            bad("Price", "10.251");
            bad("Price", "0");
            bad("OrderQty", "100.5");
            bad("OrderQty", "0");
        } else {
            bad("ExecType", "X");
            bad("BidApplSeqNum", "0");
            bad("OfferApplSeqNum", "0");
            bad("TradePrice", "10.251");
            bad("TradePrice", "0");
            bad("TradeQty", "100.5");
            bad("TradeQty", "-100");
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
        normalized_with_metadata(path);
        sze_orders(path);
        sze_trades(path);
        sze_precision(path);
        quoted_fields(path);
        malformed(path);
        malformed_sze(path);
        std::filesystem::remove(path);
    } catch (const std::exception& error) {
        std::cerr << "parser test failed: " << error.what() << '\n';
        return 1;
    }
}
