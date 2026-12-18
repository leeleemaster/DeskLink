#pragma once
#include <cstdint>
#include <string>
#include <stdexcept>
namespace bridge {
// A ticket can only request one fixed status for a chat chosen on the desktop.
// No email body is used. Monotonic milliseconds prevent wall-clock changes.
struct Ticket {
    std::wstring subject;
    std::uint64_t end=0, next=0;
    static bool valid(const std::wstring& s) {
        const std::wstring prefix=L"[DeskLink 상태조회] ";
        return s.size()==prefix.size()+8 && s.compare(0,prefix.size(),prefix)==0 &&
               s.find_first_not_of(L"ABCDEF0123456789",prefix.size())==std::wstring::npos;
    }
    static Ticket create(const std::wstring& digits,std::uint64_t now) {
        Ticket t{L"[DeskLink 상태조회] "+digits,now+30*60000,now};
        if(!valid(t.subject)) throw std::invalid_argument("상태 조회 번호를 만들 수 없습니다.");
        return t;
    }
    bool active() const {return !subject.empty();}
    bool expired(std::uint64_t now) const {return now>=end;}
    bool due(std::uint64_t now) const {return active() && !expired(now) && now>=next;}
    void stop(){*this={};}
    bool take(const std::wstring& matched,std::uint64_t now) {
        if(expired(now)) stop();
        if(!active() || matched!=subject) return false;
        stop(); return true;
    }
};
}
