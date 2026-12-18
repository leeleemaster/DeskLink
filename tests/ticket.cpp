#include "ticket.hpp"
#include <iostream>
int main() {
    using bridge::Ticket;
    Ticket t=Ticket::create(L"1A2B3C4D",100);
    auto exact=t.subject;
    if(!t.due(100) || t.due(99) || t.due(t.end)) return 1;
    if(Ticket::valid(exact+L" ") || Ticket::valid(L"RE: "+exact) ||
       Ticket::valid(L"[DeskLink 상태조회] 55555Z55") || Ticket::valid(L"")) return 2;
    if(t.take(L"[DeskLink 상태조회] 1A2B3C41",105) || t.take(exact+L" extra",115)) return 3;
    if(!t.take(exact,126) || t.take(exact,127) || t.active()) return 4;
    t=Ticket::create(L"1A2B3C4D",0);
    if(t.take(exact,1800000) || t.active()) return 5;
    t=Ticket::create(L"1A2B3C4D",0);t.stop();
    if(t.take(exact,10)) return 6;
    std::cout<<"PASS: exact status query, invalid subject, single use, expiration, cancellation\n";
}
