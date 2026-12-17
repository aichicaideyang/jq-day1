cmake_minimum_required(VERSION 3.20)
project(jq_day1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    add_compile_options(-Wall -Wextra -Wpedantic -Wconversion -Wshadow)
endif()

add_library(jq_csv src/csv.cpp)
target_include_directories(jq_csv PUBLIC include src)

add_executable(jq_inspect tools/inspect_inputs.cpp)
target_link_libraries(jq_inspect PRIVATE jq_csv)

include(CTest)
if(BUILD_TESTING)
    add_executable(parser_test tests/parser_test.cpp)
    target_link_libraries(parser_test PRIVATE jq_csv)
    add_test(NAME parser COMMAND parser_test "${CMAKE_CURRENT_BINARY_DIR}/parser-test-data")

    set(smoke "${CMAKE_CURRENT_SOURCE_DIR}/tests/smoke")
    add_test(NAME inspect_sze COMMAND jq_inspect "${smoke}/sze_order.csv" "${smoke}/sze_trade.csv")
    set_tests_properties(inspect_sze PROPERTIES
        PASS_REGULAR_EXPRESSION "orders=4 trades=2 cancels=2 volume_shares=300 turnover_yuan=3073[.]00")

    add_test(NAME trace_orders COMMAND jq_inspect "${smoke}/sze_order.csv" "${smoke}/sze_trade.csv" --trace-orders)
    set(trace_metadata "SecurityID,ChannelNo,sequenceNo,ApplSeqNum,clockAtArrival,TransactTime")
    set_tests_properties(trace_orders PROPERTIES
        PASS_REGULAR_EXPRESSION "${trace_metadata},Side,OrderType,Price,OrderQty\n1,2011,1,101,1655256600000123,20220615093000000,1,2,102500,100")

    add_test(NAME trace_trades COMMAND jq_inspect "${smoke}/sze_order.csv" "${smoke}/sze_trade.csv" --trace-trades)
    set_tests_properties(trace_trades PROPERTIES
        PASS_REGULAR_EXPRESSION
            "${trace_metadata},ExecType,BidApplSeqNum,OfferApplSeqNum,TradePrice,TradeQty,nts,cvl,cto\n1,2011,4,104,1655256600002124,20220615093000002,F,101,103,102500,100,1,100,1025[.]00\n[^\n]*\n1,2011,7,107,1655256600004123,20220615093000004,4,102,0,0,100,2,300,3073[.]00\n")
endif()
