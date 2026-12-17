#include "jq/snapshot.hpp"
#include "jq/csv.hpp"

namespace jq {

void write_header(std::ostream& out) {
    out << "caa,secid,sno,asn,tst,nts,cvl,cto,lpr,opx,"
           "bp1,bp2,bp3,bp4,bp5,ap1,ap2,ap3,ap4,ap5,"
           "bs1,bs2,bs3,bs4,bs5,as1,as2,as3,as4,as5\n";
}

void write_snapshot(std::ostream& out, const Snapshot& s) {
    out << s.caa << ',' << s.secid << ',' << s.sno << ',' << s.asn << ',' << s.tst
        << ',' << s.nts << ',' << s.cvl;
    const auto amount = [&](std::int64_t raw) {
        out << ',';
        write_yuan(out, raw);
    };
    amount(s.cto);
    amount(s.lpr);
    amount(s.opx);
    for (const auto price : s.bp) amount(price);
    for (const auto price : s.ap) amount(price);
    for (const auto qty : s.bs) out << ',' << qty;
    for (const auto qty : s.as) out << ',' << qty;
    out << '\n';
}

} // namespace jq
