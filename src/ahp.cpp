#include "ahp.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <set>
#include <stdexcept>

namespace bridge {
namespace {
using J = nlohmann::json;
using S = std::string;
constexpr auto root = "ahp-root://";
void check(bool ok, const char* why = "AHP 응답 형식이 다릅니다. 설치된 VS Code와 호환되는지 확인하세요.") {
    if (!ok) throw std::runtime_error(why);
}
const J& field(const J& obj, const char* key) {
    static const J empty;
    auto it = obj.find(key);
    return it == obj.end() ? empty : *it;
}
S str(const J& obj, const char* key) {
    auto& value = field(obj, key);
    return value.is_string() ? value.get<S>() : S{};
}
int flags(const J& obj) {
    auto& value = field(obj,"status");
    check(value.is_number_integer() && value >= 0 && value <= 2147483647);
    return value.get<int>();
}
bool validUri(const S& uri) {
    return uri.size() < 4096 && uri.find(":/") != S::npos &&
        std::none_of(uri.begin(),uri.end(),[](unsigned char c){return c <= 32 || c == 127;});
}
bool provided(const J& obj, const char* k) {
    return !field(obj,k).is_null();
}
bool full(const J& chat) {
    return (!provided(chat,"provider") || str(chat,"provider")=="copilot") &&
           (!provided(chat,"interactivity") || str(chat,"interactivity")=="full");
}
struct Client {
    Wire& wire;
    S id;
    int seq = 0;
    using Clock=std::chrono::steady_clock;
    Clock::time_point deadline=Clock::now()+std::chrono::seconds(15);
    Client(Wire& w, const S& cid):wire(w),id(cid) {
        check(!id.empty());
        auto init=rpc("initialize",{{"channel",root},{"protocolVersions",{"1.1.0","1.0.0"}},
            {"clientId",id},{"initialSubscriptions",J::array()},{"locale","ko"}});
        auto v=str(init,"protocolVersion");
        check(v=="1.1.0" || v=="1.0.0","이 호스트가 선택한 AHP 버전은 지원하지 않습니다.");
    }
    J read() {
        auto left=std::chrono::duration_cast<std::chrono::milliseconds>(deadline-Clock::now()).count();
        check(left>0,"AHP 응답 시간이 초과됐습니다.");
        auto raw=wire.read(static_cast<unsigned>(std::min<long long>(left,6000)));
        check(raw.size()<=16*1024*1024,"응답이 너무 큽니다. 짧은 대화를 선택하세요.");
        auto msg=J::parse(raw,[](int depth,J::parse_event_t,J&){
            check(depth<=128); return true;
        },false);
        check(msg.is_object() && str(msg,"jsonrpc")=="2.0");
        if (msg.contains("method") && msg.contains("id")) {
            // No tool, resource, or credential provider is registered by this client.
            auto& n=field(msg,"id");
            check(n.is_number_integer() || n.is_string());
            wire.write(J{{"jsonrpc","2.0"},{"id",n},{"error",{{"code",-32601},{"message","Method not found"}}}}.dump());
        }
        return msg;
    }
    J rpc(const char* method, J params) {
        ++seq;
        wire.write(J{{"jsonrpc","2.0"},{"id",seq},{"method",method},{"params",std::move(params)}}.dump());
        for(int i=0;i<256;++i) {
            auto msg=read();
            if (msg.contains("method") || field(msg,"id")!=seq) continue;
            if (msg.contains("error")) {
                if (seq==1) throw std::runtime_error("AHP 초기화가 거절됐습니다. 버전과 연결 권한을 확인하세요.");
                throw std::runtime_error("호스트가 조회를 거절했습니다. 세션과 접근 권한을 확인하세요.");
            }
            check(field(msg,"result").is_object());
            return std::move(msg["result"]);
        }
        throw std::runtime_error("조회 응답을 확인할 수 없습니다.");
    }
    J snapshot(const S& uri,int turns=0) {
        J params={{"channel",uri}};
        if(turns>0) params["view"]={{"turns",turns}};
        auto res=rpc("subscribe",std::move(params));
        auto& snap=res["snapshot"];
        check(str(snap,"resource")==uri && field(snap,"state").is_object(),"요청한 채널과 스냅샷이 다릅니다.");
        return std::move(snap["state"]);
    }
    Chat inspect(const S& session, const S& expected, const S& turn) {
        check(validUri(session));
        auto ss=snapshot(session);
        check(str(ss,"provider")=="copilot" && !(flags(ss)&64) && str(ss,"lifecycle")=="ready",
            "사용 가능한 Copilot 세션이 아닙니다. VS Code에서 대화를 열어 주세요.");
        auto& chats=field(ss,"chats");
        check(chats.is_array() && !chats.empty(),"이 세션에 열린 대화가 없습니다.");
        S target=str(ss,"defaultChat");
        if (target.empty() && chats.size()==1) target=str(chats.front(),"resource");
        check(validUri(target) && target!=session && (expected.empty() || expected==target),
            "기본 대화를 확정할 수 없거나 대상이 바뀌었습니다. 대화를 다시 확인하세요.");
        auto row=std::find_if(chats.begin(),chats.end(),[&](const J& e){return str(e,"resource")==target;});
        check(row!=chats.end() && full(*row),"Copilot 기본 대화를 찾을 수 없거나 읽기 전용입니다.");
        auto cs=snapshot(target,turn.empty()?1:16);
        check(str(cs,"resource")==target && full(cs) && field(cs,"turns").is_array(),
            "대화가 변경됐거나 읽기 전용입니다.");
        Chat out;
        out.uri=target; out.title=str(cs,"title"); out.status=flags(cs);
        check(!(out.status&64),"보관된 대화입니다.");
        out.writable=(out.status & (1|2|8|16))==1 && !(flags(ss)&(8|16)) &&
            !provided(cs,"activeTurn") && !provided(cs,"steeringMessage") && !provided(cs,"draft") &&
            field(cs,"queuedMessages").empty() && field(ss,"inputNeeded").empty();
        if (turn.empty()) return out;
        if (str(field(cs,"activeTurn"),"id")==turn) out.turnState="active";
        for (const auto& t:field(cs,"turns")) {
            if (str(t,"id")!=turn) continue;
            out.turnState=str(t,"state");
            if (out.turnState!="complete") break;
            auto& parts=field(t,"responseParts");
            check(parts.is_array());
            for (const auto& p:parts) {
                if (str(p,"kind")!="markdown") continue;
                out.reply+=str(p,"content");
                check(out.reply.size()<=128*1024 && out.reply.find('\0')==S::npos,
                      "답변이 너무 길거나 표시할 수 없는 문자가 있습니다. VS Code에서 확인하세요.");
            }
            break;
        }
        return out;
    }
    void send(const S& uri,const S& turn,const S& now, const S& text, bool& attempted) {
        J a={{"type","chat/turnStarted"},{"turnId",turn},{"startedAt",now},
             {"message",{{"text",text},{"origin",{{"kind","user"}}}}}};
        J msg={{"jsonrpc","2.0"},{"method","dispatchAction"},
              {"params",{{"channel",uri},{"clientSeq",1},{"action",std::move(a)}}}};
        auto bytes=msg.dump();
        attempted=true;
        wire.write(bytes);
        for(int i=0;i<256;++i) {
            auto e=read();
            if (str(e,"method")!="action") continue;
            auto& p=field(e,"params"); auto& o=field(p,"origin"); auto& act=field(p,"action");
            if (str(p,"channel")!=uri || str(o,"clientId")!=id || field(o,"clientSeq")!=1) continue;
            check(!provided(p,"rejectionReason"),"호스트가 요청을 거절했습니다. VS Code를 확인하세요.");
            check(str(act,"type")=="chat/turnStarted" && str(act,"turnId")==turn,"요청 확인 정보가 다릅니다.");
            return;
        }
        throw std::runtime_error("요청의 접수 여부를 확인하지 못했습니다.");
    }
};
}
std::vector<Session> listCopilot(Wire& w,const S& cid) {
    Client client(w,cid); std::vector<Session> result; std::set<S> seen;
    J q={{"channel",root},{"limit",50}};
    for(int page=0;page<3;++page) {
        auto listing=client.rpc("listSessions",q);
        auto& rows=field(listing,"items"); check(rows.is_array());
        for(auto& row:rows) {
            if(str(row,"provider")!="copilot") continue;
            auto s=str(row,"resource"); int status=flags(row);
            if(!validUri(s) || (status&64) || !seen.insert(s).second) continue;
            result.push_back({s,str(row,"title"),status});
            if(result.size()>=150) return result;
        }
        auto cursor=str(listing,"nextCursor"); if(cursor.empty()) break;
        q["cursor"]=cursor;
    }
    return result;
}
Chat inspectChat(Wire& w,const S& cid,const S& session,const S& expected,const S& turn) {
    return Client(w,cid).inspect(session,expected,turn);
}
void submit(Wire& w,const S& cid,const S& session,const S& expected,const S& turn,
            const S& now,const S& text,bool& attempted) {
    attempted=false;
    check(!turn.empty() && !expected.empty() && !now.empty() && text.size()<=65536 &&
          text.find('\0')==S::npos && text.find_first_not_of(" \t\n\r")!=S::npos,"질문이나 대상 대화를 확인하세요.");
    Client client(w,cid);
    auto chat=client.inspect(session,expected,turn);
    check(chat.writable && chat.turnState.empty(),"작업, 승인 대기 또는 초안이 있습니다. 먼저 VS Code에서 확인하세요.");
    client.send(chat.uri,turn,now,text,attempted);
}
}
