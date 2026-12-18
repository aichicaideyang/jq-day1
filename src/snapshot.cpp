#include "jq/snapshot.hpp"
#include "jq/csv.hpp"

namespace jq {

void write_header(std::ostream& out) {
    out << "caa,secid,sno,asn,tst,nts,cvl,cto,lpr,opx,"
           "bp5,bp4,bp3,bp2,bp1,ap1,ap2,ap3,ap4,ap5,"
           "bs5,bs4,bs3,bs2,bs1,as1,as2,as3,as4,as5\n";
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
    for (auto index = depth; index > 0; --index) amount(s.bp[index - 1]);
    for (const auto price : s.ap) amount(price);
    for (auto index = depth; index > 0; --index) out << ',' << s.bs[index - 1];
    for (const auto qty : s.as) out << ',' << qty;
    out << '\n';
}

} // namespace jq
