#include "csv.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>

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
    auto first = reader.next().value();
    auto second = reader.next().value();
    auto third = reader.next().value();
    check(!reader.next(), "expected EOF after third order");
    check(first.seq == 17 && first.channel == 2011 && first.time == 34201234,
          "incorrect sequence, channel or milliseconds");
    const auto& limit = std::get<Submission>(first.data);
    check(limit.type == OrderType::Limit && limit.side == Side::Buy &&
          limit.order.seq == 17 && limit.order.id == 101 && limit.order.price == 1000 &&
          limit.order.qty == 300, "incorrect limit order");
    const auto& market = std::get<Submission>(second.data);
    check(market.side == Side::Sell && market.type == OrderType::MarketIOC &&
          market.order.price == 0 && market.order.id == 102, "incorrect market IOC");
    check(std::get<Submission>(third.data).type == OrderType::OwnBest, "incorrect own best");
}

void trades(const Path& path) {
    write_csv(path, "time,seq,sell_id,buy_id,type,qty,price\n"
                    "09:30:00.000,21,102,101,T,100,1000\n"
                    "09:30:00.300,23,0,101,C,200,0\n"
                    "09:30:00.301,25,102,0,C,400,0\n");
    Reader reader(path, Input::Trades);
    auto event = reader.next().value();
    const auto& fill = std::get<Fill>(event.data);
    check(!event.channel && event.seq == 21 && fill.buy_id == 101 && fill.sell_id == 102 &&
          fill.price == 1000 && fill.qty == 100, "incorrect fill or absent channel");
    auto buy = std::get<Cancel>(reader.next().value().data);
    auto sell = std::get<Cancel>(reader.next().value().data);
    check(buy.side == Side::Buy && buy.id == 101 && buy.qty == 200, "incorrect buy cancel");
    check(sell.side == Side::Sell && sell.id == 102 && sell.qty == 400, "incorrect sell cancel");
    check(!reader.next(), "expected EOF after third trade");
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
        {"1,09:30:00.000,101,\"B\",L,1000,100", "CSV"},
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
} // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected a writable test directory");
        std::filesystem::create_directories(argv[1]);
        auto path = Path(argv[1]) / "parser_fixture.csv";
        orders(path);
        trades(path);
        malformed(path);
        std::filesystem::remove(path);
    } catch (const std::exception& error) {
        std::cerr << "parser test failed: " << error.what() << '\n';
        return 1;
    }
}
