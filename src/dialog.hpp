#pragma once
#include "mail_policy.hpp"
#include <algorithm>
#include <cstdint>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace bridge::dialog {
using W=std::wstring;
using Stamp=long long;
struct Pending {
    int sequence=0;
    W text;
};
struct Exchange {
    W user,assistant;
};
inline W trim(const W& text) {
    constexpr auto ws=L" \r\n\t";
    auto a=text.find_first_not_of(ws);
    return a==W::npos ? W{} : text.substr(a,text.find_last_not_of(ws)-a+1);
}
inline bool validCode(const W& code){
    return code.size()==8 && code.find_first_not_of(L"0123456789ABCDEF")==W::npos;
}
inline bool sensitive(const W& s) {
    W w=s;
    std::transform(w.begin(),w.end(),w.begin(),[](wchar_t c)->wchar_t{
        return c>=L'A' && c<=L'Z'?c+32:c;
    });
    for(auto marker:{L"-----begin private key", L"-----begin rsa private key", L"-----begin openssh private key",
                     L"-----begin ec private key",L"authorization: bearer ",L"github_pat_",L"ghp_",L"sk-proj-"})
        if(w.find(marker)!=W::npos)return true;
    return false;
}
// A single desktop opt-in. One pending question, no replay after an ambiguous send.
class Session {
    Stamp since, startTick;
    int minutes;
    bool stopped=false;
    std::set<W> attempted;
    int sequence=0;
    std::optional<Pending> queued;
    std::vector<Exchange> history;
public:
    static constexpr int maxTurns=20;
    Session(Stamp epochMs,Stamp tickMs,int duration=60):since(epochMs),startTick(tickMs),minutes(duration) {
        if(duration<1 || duration>60 || since<=0 || startTick<0)throw std::invalid_argument("세션 시간을 확인하세요.");
    }
    Stamp sinceMs()const{return since;}
    bool live(Stamp now,Stamp tick)const{
        const Stamp limit=minutes*60000LL;
        return !stopped && now>=since-2000 && now<since+limit && tick>=startTick && tick<startTick+limit && sequence<maxTurns;
    }
    void stop(){stopped=true;queued.reset();history.clear();attempted.clear();}
    const std::vector<Exchange>& context()const{return history;}
    int count()const{return sequence;}
    template<class Row>
    std::optional<Pending> pick(const std::vector<Row>& rows,Stamp now,Stamp tick) {
        if(!live(now,tick)||queued)return {};
        for(auto& row:rows){
            if(!mailpolicy::validId(row.id)||row.sentAt<(since/1000)*1000 || row.sentAt>now+2000 ||
               row.body.size()>4000 || !mailpolicy::validText(row.body,true))continue;
            W q=trim(row.body);
            if(q.empty() || !attempted.insert(row.id).second)continue;
            queued=Pending{sequence+1,std::move(q)};
            return queued;
        }
        return {};
    }
    template<class Sender>
    void answer(int seq,W reply,Stamp now,Stamp tick,Sender send) {
        if(!live(now,tick)||!queued||seq!=queued->sequence)
            throw std::runtime_error("대화 시간이 지났거나 응답 대상이 다릅니다.");
        reply=trim(reply);
        if(reply.empty()||reply.size()>8000||!mailpolicy::validText(reply,true)||sensitive(reply))
            throw std::runtime_error("빈 답변이거나 응답 본문의 길이와 형식을 확인해야 합니다.");
        W question=std::move(queued->text);
        queued.reset();
        ++sequence;  // reserve the one send before Outlook can observe it
        try {send(reply);}
        catch(...){stop();throw;}
        if(!sensitive(question)) {
            if(history.size()==4) history.erase(history.begin());
            history.push_back({std::move(question),std::move(reply)});
        }
    }
};
}
