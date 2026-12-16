# Each failing run must return a nonzero exit code and produce no summary.
function(check_rejection rows diagnostic)
    file(WRITE "${DATA}/invalid_trade.csv"
        "sequenceNo,clockAtArrival,SecurityID,channelNo,ApplSeqNum,TransactTime,ExecType,BidApplSeqNum,OfferApplSeqNum,TradePrice,TradeQty\n"
        "${rows}")
    execute_process(
        COMMAND "${INSPECT}" "${SMOKE}/sze_order.csv" "${DATA}/invalid_trade.csv"
        RESULT_VARIABLE code OUTPUT_VARIABLE summary ERROR_VARIABLE error)
    if(NOT code EQUAL 1 OR NOT summary STREQUAL "" OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "Unexpected result ${code}, output [${summary}], error [${error}]")
    endif()
endfunction()

set(first "4,1655256600002124,000001,2011,104,20220615093000002,F,101,103")
set(second "5,1655256600002125,000001,2011,105,20220615093000002,F,102,103")
check_rejection("4,1655256600002124,300001,2011,104,20220615093000002,F,101,103,10.25,100\n"
    "line 2: SecurityID")
check_rejection("${first},10.25,100\n${second},10.241,1\n" "line 3: TradePrice")
check_rejection("${first},0.02,9223372036854775807\n" "line 2: turnover_fen overflow")
check_rejection("${first},0.02,4611686018427387903\n${second},0.02,1\n" "line 3: turnover_fen overflow")
check_rejection("${first},0.01,9223372036854775807\n${second},0.01,1\n" "line 3: volume_shares overflow")
