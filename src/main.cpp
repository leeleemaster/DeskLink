#include "ahp.hpp"
#include "outlook.hpp"
#include "ticket.hpp"
#include "mail_policy.hpp"
#include <mutex>
#include <windows.h>
#include <objbase.h>
#include <algorithm>
#include <cstdio>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
namespace {
using namespace bridge;
using W=std::wstring;
using S=std::string;
W wide(const S& s) {
    if(s.empty()) return {};
    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),(int)s.size(),nullptr,0);
    if(n<=0 || s.find('\0')!=S::npos) return L"표시할 수 없는 문자열";
    W w(n,0); MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),(int)s.size(),w.data(),n); return w;
}
S utf8(const W& w) {
    int n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,w.data(),(int)w.size(),nullptr,0,nullptr,nullptr);
    if(n<=0) throw std::runtime_error("텍스트 인코딩을 확인하세요.");
    S s(n,0); WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,w.data(),(int)w.size(),s.data(),n,nullptr,nullptr);return s;
}
S newId() {
    GUID guid{}; wchar_t buf[40]{};
    if(FAILED(CoCreateGuid(&guid)) || StringFromGUID2(guid,buf,40)!=39) throw std::runtime_error("ID를 만들지 못했습니다.");
    return utf8(W(buf+1,36));
}
S utc() {
    SYSTEMTIME t{}; GetSystemTime(&t); char b[48];
    std::snprintf(b,sizeof b,"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",unsigned(t.wYear),unsigned(t.wMonth),
        unsigned(t.wDay),unsigned(t.wHour),unsigned(t.wMinute),unsigned(t.wSecond),unsigned(t.wMilliseconds));
    return b;
}
bool has(const W& w) {return w.find_first_not_of(L" \r\n\t")!=W::npos;}
W single(W s) {
    for(auto& c:s) if(c<32 || (c>=0x202a && c<=0x202e) || (c>=0x2066 && c<=0x2069)) c=L' ';
    if(s.size()>96) s=s.substr(0,95)+L"…";
    return s;
}
W lines(const W& s) {
    W out; wchar_t last=0;
    for(auto c:s) {
        if(c==L'\n' && last!=L'\r') out+=L'\r';
        out+=c; last=c;
    }
    return out;
}
Brief state(int f) {
    if(f&16) return Brief::waiting;
    if(f&2) return Brief::failed;
    if(f&8) return Brief::running;
    if(f&1) return Brief::idle;
    return Brief::unknown;
}
W word(int f) {
    switch(state(f)){
        case Brief::running:return L"진행 중";
        case Brief::idle:return L"대기 중";
        case Brief::waiting:return L"입력 필요";
        case Brief::failed:return L"오류";
        default:return L"상태 미확인";
    }
}
struct Target {LocalHost host; Session session;};
struct Model {
    bool demo=true, watch=false;
    Ticket ticket;
    bool armed() const {return watch || ticket.active();}
    ULONGLONG until=0;
    W account, outText=L"모의 계정  ·  실제 메일 접근 없음", hostText=L"모의 세션  ·  VS Code 연결 없음";
    W info=L"모의 체험입니다. 요청을 골라 본문을 확인한 뒤 대화를 선택하세요.", question, answer;
    std::vector<Mail> mails;
    std::vector<Target> targets;
    int mail=-1, selection=-1;
    Chat chat;
    S turn;
    bool selected() const {return selection>=0 && selection<(int)targets.size();}
    Target& current() {return targets.at(selection);}
    void clearChat(){chat={};turn.clear();watch=false;until=0;ticket.stop();}
};
Model sample() {
    Model m;
    m.mails={{L"sample1",L"[DeskLink] DB 예외 처리",L"DB 연결이 끊겼을 때 재시도 조건을 검토해 주세요.\r\n파일은 수정하지 마세요."},
             {L"sample2",L"[DeskLink] 빌드 점검",L"빌드가 실패할 때 어떤 로그부터 확인하면 될까요?"}};
    m.targets={{{L"예시",L""},{"copilot:/01","DB 예외 처리",1}},{{L"예시",L""},{"copilot:/02","빌드 점검",1}}};
    return m;
}
Model current=sample();
mailpolicy::Attempts sent;
std::mutex completedLock;
std::unique_ptr<Model> completed;
bool duplicate(const Model& m) {
    return !m.demo && m.mail>=0 && sent.seen(m.account,m.mails.at(m.mail).id);
}
W problem(const std::exception& e) {
    S msg=e.what();
    // Avoid showing raw parse errors or COM property values.
    if(msg.empty() || msg.size()>600 || msg[0]=='[') return L"연결 응답 또는 데이터 형식을 확인하세요.";
    return wide(msg);
}
void discover(Model& m) {
    m=Model{}; m.demo=false;
    try{
        m.account=probeOutlook().smtp;
        m.outText=L"연결됨   "+m.account;
    }catch(const std::exception& e){m.outText=problem(e);}
    try{
        auto hosts=editorHosts(); W last; int errors=0,checked=0;
        for(auto& host:hosts) {
            if(checked++>=8) break;
            try{
                auto w=connectLocal(host);
                for(auto& s:listCopilot(*w,newId())) m.targets.push_back({host,s});
            }catch(const std::exception& e){last=problem(e);++errors;}
        }
        if(hosts.empty()) m.hostText=L"확인된 VS Code 호스트 없음. 로컬 AHP를 지원하는 창을 확인하세요.";
        else if(m.targets.empty()) m.hostText=errors ? last : L"AHP 연결됨. 조회 가능한 Copilot 세션이 없습니다.";
        else m.hostText=L"Copilot 세션 "+std::to_wstring(m.targets.size())+L"개"+(errors? L"   ·   일부 창 조회 실패":L"");
    }catch(const std::exception& e){m.hostText=problem(e);}
    m.info=L"연결 확인을 마쳤습니다. 메일은 ‘요청 조회’로 불러옵니다. 세션이 없으면 질문을 복사해 직접 사용하세요.";
}
constexpr UINT done=WM_APP+1;
enum Id {Demo=100,Connect,Fetch,MailPick,ChatPick,View,Question,Copy,Send,Refresh,Clear,Answer,Draft,Notice,Info,Out,Host,ChatLine,Badge,Query};
HWND win=nullptr;
HFONT normal=nullptr,bold=nullptr,large=nullptr;
HBRUSH paper=nullptr,navy=nullptr;
double scale=1;
bool busy=false,painting=false;
int px(int x){return int(x*scale+0.5);}
HWND item(int n){return GetDlgItem(win,n);}
void set(int n,const W& w){SetWindowTextW(item(n),w.c_str());}
W get(int n){int size=GetWindowTextLengthW(item(n));W s(size+1,0);s.resize(GetWindowTextW(item(n),s.data(),size+1));return s;}
void active(int n,bool v) {EnableWindow(item(n),v && !busy);}
void update(){
    auto& m=current;
    bool ready=!m.chat.uri.empty(),pending=!m.turn.empty();
    active(Demo,true); active(Connect,true);active(Fetch,!m.account.empty()&&!m.demo && !pending && !m.armed());
    active(MailPick,!m.mails.empty() && !pending);active(ChatPick,!m.targets.empty()&&!pending&&!m.armed());
    active(View,m.selected()&&!pending&&!m.armed()); active(Question,!pending); active(Answer,true);
    active(Copy,has(get(Question)));active(Send,ready && m.chat.writable && !pending && has(get(Question)) && !m.armed() && !duplicate(m));
    active(Refresh,ready);active(Clear,true);active(Draft,(m.demo||!m.account.empty()) && has(get(Answer)));
    active(Query,!m.demo && !m.account.empty() && ready && !m.watch);
    active(Notice,!m.demo && !m.ticket.active() && !m.account.empty() && ready && (m.watch || state(m.chat.status)==Brief::running));
}
void add(int id,const W& text){SendMessageW(item(id),CB_ADDSTRING,0,(LPARAM)text.c_str());}
void render(){
    painting=true;
    auto& m=current;
    set(Badge,m.demo?L"모의 체험    /    외부 통신 없음":L"회사 PC    /    로컬 연결");
    set(Out,m.outText);set(Host,m.hostText);
    SendMessageW(item(MailPick),CB_RESETCONTENT,0,0);
    add(MailPick,m.mails.empty()? L"조회된 메일 없음  ·  아래에 직접 입력 가능":L"요청 메일을 선택하세요");
    int i=0;
    for(const auto& e:m.mails) add(MailPick,std::to_wstring(++i)+L"   "+single(e.subject));
    SendMessageW(item(MailPick),CB_SETCURSEL,m.mail+1,0);
    SendMessageW(item(ChatPick),CB_RESETCONTENT,0,0);
    add(ChatPick,m.targets.empty()?L"조회된 세션 없음":L"대상 세션을 선택하세요");
    i=0;
    for(auto& t:m.targets) add(ChatPick,std::to_wstring(++i)+L"   "+single(wide(t.session.title))+L"  ·  "+t.host.label);
    SendMessageW(item(ChatPick),CB_SETCURSEL,m.selection+1,0);
    W label=m.chat.uri.empty()? L"세션 선택 후 ‘대화 확인’을 누르세요.":word(m.chat.status)+L"  ·  "+single(wide(m.chat.title));
    if(m.watch) label=L"알림 예약됨   /   "+label;
    if(m.ticket.active()) label=L"조회 대기    "+m.ticket.subject;
    set(Query,m.ticket.active()?L"조회 중지":L"폰 상태 조회 1회");
    set(ChatLine,label);set(Notice,m.watch?L"알림 중지":L"상태 알림 1회");
    set(Send,m.demo?L"모의 질문 보내기":L"Copilot에 질문");
    set(Draft,m.demo?L"모의 초안 보기":L"Outlook 초안 열기");
    if(get(Question)!=m.question) set(Question,m.question);
    if(get(Answer)!=m.answer) set(Answer,m.answer);
    set(Info,m.info);painting=false; update();
}
bool confirm(const W& text) {
    return MessageBoxW(win,text.c_str(),L"DeskLink  |  확인",MB_YESNO|MB_DEFBUTTON2|MB_ICONQUESTION)==IDYES;
}
void run(const W& label,std::function<void(Model&)> fn) {
    if(busy) return;
    busy=true; set(Info,label); update();
    auto copy=std::make_unique<Model>(current);
    try {
        std::thread([copy=std::move(copy),fn=std::move(fn),dest=win]() mutable {
            HRESULT hr=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
            try {
                if(FAILED(hr)) throw std::runtime_error("Windows COM을 초기화할 수 없습니다.");
                fn(*copy);
            } catch(const std::exception& e){
                copy->ticket.stop();copy->watch=false;copy->info=problem(e);
            } catch(...){copy->ticket.stop();copy->watch=false;copy->info=L"작업을 마치지 못했습니다. 다른 앱의 연결 상태를 확인하세요.";}
            if(SUCCEEDED(hr)) CoUninitialize();
            {std::lock_guard<std::mutex> lock(completedLock);completed=std::move(copy);}
            PostMessageW(dest,done,0,0);
        }).detach();
    } catch(...){busy=false;set(Info,L"작업 스레드를 시작하지 못했습니다.");update();}
}
void snapshot(Model& m,bool timer) {
    if(m.demo) {
        if(!m.turn.empty()) {
            m.chat.status=1; m.chat.turnState="complete";
            m.answer=m.selection==0 ? L"[예시] 일시적인 연결 끊김에만 제한적으로 재시도하세요.\r\n커밋 여부를 모르는 쓰기는 중복 처리를 먼저 확인하세요." :
                                      L"[예시] 빌드 로그에서 첫 번째 오류를 확인한 뒤 대상 플랫폼과 누락된 경로를 점검하세요.";
            m.info=L"고정된 예시 답변입니다. ‘모의 초안 보기’로 확인하세요.";
        } else {
            m.chat={"sample",m.current().session.title,1,true,{},{}};
            m.info=L"예시 대화가 선택됐습니다. 질문을 검토한 뒤 아래 버튼을 누르세요.";
        }
        return;
    }
    auto& t=m.current();
    auto w=connectLocal(t.host);
    auto ch=inspectChat(*w,newId(),t.session.uri,m.chat.uri,m.turn);
    w.reset();m.chat=std::move(ch);
    auto& c=m.chat;
    if(!m.turn.empty()) {
        if(c.turnState=="complete") {
            if(!timer || m.answer.empty()) m.answer=lines(wide(c.reply));
            m.info=m.answer.empty()?L"작업이 끝났지만 표시할 본문이 없습니다. VS Code에서 확인하세요.":L"접수한 질문의 답변입니다. 민감한 내용을 지운 후 초안을 열어 보세요.";
        } else if(c.turnState=="active") m.info=L"Copilot이 처리 중입니다. 잠시 후 ‘답변 확인’을 누르세요.";
        else if(c.turnState=="error" || c.turnState=="cancelled") m.info=L"요청이 실패했거나 취소됐습니다. VS Code에서 확인하세요.";
        else m.info=L"이 요청의 답변을 찾지 못했습니다. 중복 전송하지 말고 VS Code에서 먼저 확인하세요.";
    } else m.info=c.writable ? L"선택한 기본 대화를 확인했습니다. 질문과 대상이 맞는지 확인하세요." : L"대화에 진행 중인 작업, 남은 초안 또는 다른 제한이 있습니다. VS Code에서 확인하세요.";
    auto now=state(c.status);
    if(now==Brief::waiting) m.info=L"PC에서 입력 또는 승인이 필요합니다. VS Code에서 요청 내용을 확인하세요.";
    if(m.watch && (GetTickCount64()>=m.until || now==Brief::unknown || (!m.turn.empty() && c.turnState.empty()))){
        m.watch=false;m.info+=L"  ·  알림 예약이 끝났습니다.";return;
    }
    if(m.watch && now!=Brief::running) {
        m.watch=false;
        sendSelfStatus(m.account,now);
        m.info+=L"  ·  상태 알림을 Outlook에 전달했습니다.";
    }
}
void pollTicket(Model& m) {
    auto subject=m.ticket.subject;
    if(m.ticket.expired(GetTickCount64())){m.ticket.stop();m.info=L"상태 조회 시간이 지났습니다.";return;}
    if(!hasStatusQuery(m.account,subject)) {
        m.info=L"휴대폰에서 본인에게 새 메일을 보내세요. 제목을 정확히 입력하세요.   "+subject;
        m.ticket.next=GetTickCount64()+35000;
        return;
    }
    auto& t=m.current();
    auto w=connectLocal(t.host);
    auto checked=inspectChat(*w,newId(),t.session.uri,m.chat.uri);
    w.reset();
    if(!m.ticket.take(subject,GetTickCount64())){m.info=L"조회 시간이 지나서 보내지 않았습니다.";return;}
    m.chat.status=checked.status;
    sendSelfStatus(m.account,state(checked.status));
    m.info=L"본인 요청 1건을 확인해 상태 한 줄을 Outlook에 전달했습니다. 예약이 종료됐습니다.";
}
void submitQuestion(Model& m) {
    if(m.demo){
        m.turn="sample";m.chat.status=8;m.chat.writable=false;
        m.info=L"모의 질문이 접수됐습니다. 오른쪽의 ‘답변 확인’을 눌러 보세요.";return;
    }
    auto& t=m.current();auto w=connectLocal(t.host);auto turn=newId();
    bool attempted=false;
    try{
        submit(*w,newId(),t.session.uri,m.chat.uri,turn,utc(),utf8(m.question),attempted);
        m.turn=turn;m.chat.status=8;m.chat.writable=false;
        m.info=L"질문이 접수됐습니다. ‘답변 확인’으로 같은 요청의 답변을 가져오세요.";
    }catch(const std::exception& e){
        if(!attempted) throw;
        m.turn=turn;m.chat.writable=false;m.chat.status=0;
        m.info=problem(e)+L"  자동 재시도하지 않습니다. ‘답변 확인’ 또는 VS Code로 확인하세요.";
    }
}
bool fresh() {
    return (current.demo || (!current.armed() && current.turn.empty() && !has(current.question) && !has(current.answer))) ||
        confirm(L"현재 질문, 답변, 예약과 추적 정보를 이 창에서 지울까요?\nVS Code에서 진행 중인 작업에는 영향을 주지 않습니다.");
}
void command(int id,int event) {
    if(busy || painting) return;
    auto& m=current;
    if(event==EN_CHANGE && (id==Question || id==Answer)) {
        (id==Question?m.question:m.answer)=get(id); update(); return;
    }
    if(event==CBN_SELCHANGE) {
        int i=(int)SendMessageW(item(id),CB_GETCURSEL,0,0)-1;
        if(id==MailPick && m.turn.empty()){
            if(i==m.mail) return;
            if(!m.demo && (has(m.question)||has(m.answer)) && !confirm(L"현재 편집 중인 내용을 지우고 새 요청을 열까요?")) {render();return;}
            m.mail=i;m.question=i<0?L"":lines(m.mails.at(i).body);m.answer.clear();
            m.info=duplicate(m)?L"이 실행 중에 이미 전송을 시도한 메일입니다. VS Code에서 접수 여부를 확인하세요.":L"질문을 직접 편집할 수 있습니다. 서명과 민감한 내용은 지워 주세요.";
        }else if(id==ChatPick && m.turn.empty() && !m.armed()) {
            m.selection=i;m.clearChat();m.info=L"‘대화 확인’으로 기본 대화와 현재 상태를 조회하세요.";
        }
        render();return;
    }
    if(event!=BN_CLICKED) return;
    switch(id){
    case Demo: if(fresh()){current=sample();render();}break;
    case Connect:
        if(fresh()) run(L"클래식 Outlook 계정과 VS Code 호스트를 확인 중입니다. Outlook에 확인 창이 열릴 수 있습니다.",discover);
        break;
    case Fetch:
        if(!m.demo && !m.account.empty() && m.turn.empty() && !m.armed() &&
            ((!has(m.question)&&!has(m.answer)) || confirm(L"편집 중인 내용을 지우고 요청 메일 목록을 다시 조회할까요?")))
            run(L"최근 받은 편지와 보낸 편지에서 본인에게 보낸 요청을 대조하고 있습니다.",[](Model& a){
                a.mails.clear();a.mail=-1;a.question.clear();a.answer.clear();
                a.mails=recentSelf(a.account);
                a.info=a.mails.empty()?L"일치하는 메일이 없습니다. [DeskLink] 뒤 공백, 본인 주소, 첨부 없는 새 메일과 동기화를 확인하세요.":
                    L"본인에게 보낸 요청 "+std::to_wstring(a.mails.size())+L"건이 있습니다. 왼쪽에서 하나를 선택하세요.";
            });
        break;
    case View:case Refresh:
        if(m.selected() && (m.turn.empty() || !has(m.answer) || confirm(L"답변을 새로 조회하면 편집한 답변을 덮어쓸 수 있습니다. 계속할까요?")))
            run(L"선택한 세션의 기본 대화를 확인하고 있습니다.",[](Model& a){snapshot(a,false);});
        break;
    case Send:
        if(!m.selected() || !m.turn.empty() || !m.chat.writable || m.armed() || duplicate(m) || !has(m.question)) break;
        if(!m.demo) {
            auto pos=m.question.find_first_not_of(L" \t\n\r");
            if(!mailpolicy::validText(m.question,true)){set(Info,L"숨겨진 제어 문자나 방향 표시가 섞여 있습니다. 질문을 확인하세요.");break;}
            if(pos!=W::npos && (m.question[pos]==L'!' || m.question[pos]==L'/')){
                set(Info,L"명령 접두사로 시작하는 입력은 보낼 수 없습니다. 일반 문장으로 질문을 작성하세요."); break;
            }
            W target=m.current().host.label+L"\n세션   "+single(wide(m.current().session.title))+L"\n기본 대화   "+single(wide(m.chat.title));
            if(!confirm(target+L"\n\n왼쪽에 표시된 질문 전체를 이 대화에 보낼까요?\n현재 세션의 권한에 따라 파일 수정이나 명령 실행이 발생할 수 있습니다.\n본문과 대상, VS Code의 권한 설정을 먼저 확인하세요.")) break;
        }
        if(has(m.answer) && !confirm(L"여기서 작성한 답변을 지우고 새 질문을 보낼까요?")) break;
        m.answer.clear();
        run(L"선택한 대화의 상태를 다시 확인한 뒤 한 번만 질문을 보냅니다.",submitQuestion);break;
    case Copy:{
        HWND e=item(Question);
        SendMessageW(e,EM_SETSEL,0,-1); SendMessageW(e,WM_COPY,0,0);SetFocus(e);
        set(Info,L"선택한 질문을 클립보드에 복사했습니다. VS Code의 대상 대화에 직접 붙여넣으세요.");break;
    }
    case Draft:
        if(m.demo) MessageBoxW(win,(L"받는 사람   나\n제목   [DeskLink 답변]\n\n"+m.answer.substr(0,650)).c_str(),L"모의 초안  ·  실제 발송 없음",MB_OK);
        else if(!m.account.empty() && has(m.answer) && confirm(L"받는 사람   "+m.account+L"\n\n편집한 답변으로 Outlook 작성 창을 열까요?\n초안이 회사 메일함에 동기화될 수 있습니다. 전송은 직접 눌러 주세요."))
            run(L"본인 계정으로 초안을 여는 중입니다.",[](Model& a){
                previewSelf(a.account,L"[DeskLink 답변]",a.answer);a.info=L"Outlook 작성 창이 열렸습니다. 받는 사람과 본문을 검토한 뒤 직접 보내세요.";
            });
        break;
    case Query:{
        if(m.ticket.active()){m.ticket.stop();m.info=L"휴대폰 상태 조회를 종료했습니다.";render();break;}
        if(m.demo || m.account.empty() || m.chat.uri.empty() || m.watch) break;
        try {
            auto code=wide(newId().substr(0,8));
            for(auto& c:code) if(c>=L'a' && c<=L'f')c-=32;
            auto t=Ticket::create(code,GetTickCount64());
            if(confirm(L"받는 사람   "+m.account+L"\n대화   "+single(wide(m.chat.title))+L"\n\n30분 동안 약 40초 간격으로 본인 메일을 확인할까요?\n아래 제목으로 본인에게 새 메일을 보내면 현재 상태 한 줄을 한 번 자동 발송합니다. 본문은 읽지 않습니다.\n\n"+t.subject+L"\n\nOutlook이 별도 승인을 요청할 수 있습니다.")){
                m.ticket=Ticket::create(code,GetTickCount64());
                m.info=L"휴대폰에서 본인에게 새 메일을 보내세요. 제목을 정확히 입력하세요.   "+m.ticket.subject;
                render();
            }
        }catch(...){set(Info,L"상태 조회 번호를 만들지 못했습니다.");}
        break;
    }
    case Notice:
        if(m.watch){m.watch=false;m.info=L"상태 알림 예약을 해제했습니다.";render();break;}
        if(!m.demo && !m.ticket.active() && !m.account.empty() && !m.chat.uri.empty() && state(m.chat.status)==Brief::running &&
           confirm(L"받는 사람   "+m.account+L"\n\n선택한 대화가 진행 중에서 벗어나면 상태 한 줄을 본인에게 한 번 자동 발송할까요?\n\n대기 중 / 입력 필요 / 오류 중 하나만 보냅니다. 20초 간격으로 최대 2시간 확인합니다. 앱이 열려 있어야 하며 Outlook이 별도 승인을 요청할 수 있습니다.")){
            m.watch=true;m.until=GetTickCount64()+7200000;
            m.info=L"상태 알림을 예약했습니다. 앱을 닫거나 연결 오류가 발생하면 예약이 끝납니다.";render();
        }
        break;
    case Clear:
        if(fresh()) {
            m.clearChat();m.mail=-1;m.question.clear();m.answer.clear();m.info=L"새 질문을 준비했습니다. 대상 대화를 다시 확인하세요.";render();
        }break;
    }
}
HFONT font(int size,int weight){
    return CreateFontW(-px(size),0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY,DEFAULT_PITCH|FF_DONTCARE,L"Malgun Gothic");
}
HWND control(const wchar_t* cls,int id,const wchar_t* text,int x,int y,int w,int h,DWORD flags=0,HFONT f=nullptr,DWORD extra=0) {
    HWND c=CreateWindowExW(extra,cls,text,WS_CHILD|WS_VISIBLE|flags,px(x),px(y),px(w),px(h),
        win,(HMENU)(INT_PTR)id,GetModuleHandleW(nullptr),nullptr);
    if(!c) throw std::runtime_error("Windows 컨트롤을 만들지 못했습니다.");
    SendMessageW(c,WM_SETFONT,(WPARAM)(f?f:normal),TRUE);return c;
}
void label(int id,const wchar_t* t,int x,int y,int w,int h,HFONT font=nullptr) {
    control(L"STATIC",id,t,x,y,w,h,SS_NOPREFIX,font);
}
void button(int id,const wchar_t* t,int x,int y,int w,int h=33) {
    control(L"BUTTON",id,t,x,y,w,h,WS_TABSTOP|BS_PUSHBUTTON,(id==Send||id==Draft)?bold:normal);
}
void build() {
    normal=font(14,FW_NORMAL);bold=font(15,FW_BOLD);large=font(24,FW_BOLD);
    paper=CreateSolidBrush(RGB(244,247,250));navy=CreateSolidBrush(RGB(21,43,64));
    label(51,L"DeskLink",22,10,146,38,large);
    label(Badge,L"",168,20,302,26);
    button(Demo,L"모의 체험",520,12,101);button(Connect,L"회사 PC 연결 확인",632,12,166);
    label(0,L"Outlook",22,75,82,24,bold);label(Out,L"",111,75,686,40);
    label(0,L"VS Code",22,113,82,24,bold);label(Host,L"",111,113,686,40);
    label(0,L"01    요청 메일",22,166,202,26,bold);button(Fetch,L"요청 조회",273,158,125);
    label(0,L"02    Copilot 세션",422,166,235,26,bold);button(View,L"대화 확인",673,158,125);
    for(int i=0;i<2;++i) {
        int x=22+i*400;
        HWND box=control(L"COMBOBOX",i?ChatPick:MailPick,L"",x,199,376,230,WS_TABSTOP|WS_VSCROLL|CBS_DROPDOWNLIST|CBS_HASSTRINGS);
        SendMessageW(box,CB_SETDROPPEDWIDTH,px(462),0);
        HWND edit=control(L"EDIT",i?Answer:Question,L"",x,274,376,184,WS_TABSTOP|ES_MULTILINE|ES_AUTOVSCROLL|ES_WANTRETURN|WS_VSCROLL,nullptr,WS_EX_CLIENTEDGE);
        SendMessageW(edit,EM_SETLIMITTEXT,i?262144:16384,0);
        SendMessageW(edit,EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,MAKELPARAM(px(9),px(9)));
    }
    label(0,L"질문  ·  전송 전에 내용을 확인하세요.",22,241,376,24);
    control(L"STATIC",ChatLine,L"",422,241,376,24,SS_ENDELLIPSIS|SS_NOPREFIX);
    button(Copy,L"질문 복사",22,469,116,36); button(Send,L"Copilot에 질문",148,469,250,36);
    button(Refresh,L"답변 확인",422,469,116,36); button(Draft,L"Outlook 초안 열기",548,469,250,36);
    button(Clear,L"새 질문",22,520,116);button(Notice,L"상태 알림 1회",148,520,155);
    button(Query,L"폰 상태 조회 1회",313,520,166);
    label(0,L"오른쪽 답변은 직접 편집할 수 있습니다.",499,527,299,24);
    label(Info,L"",22,572,776,54,bold);
    render();SetTimer(win,1,20000,nullptr);
}
LRESULT CALLBACK proc(HWND h,UINT msg,WPARAM wp,LPARAM lp) {
    switch(msg) {
    case WM_CREATE:
        win=h;try{build();}catch(...){return -1;}return 0;
    case WM_ERASEBKGND:{
        RECT r; GetClientRect(h,&r);FillRect((HDC)wp,&r,paper);r.bottom=px(58);FillRect((HDC)wp,&r,navy);return 1;}
    case WM_CTLCOLORSTATIC:{
        auto dc=(HDC)wp;int id=GetDlgCtrlID((HWND)lp);
        bool head=id==Badge || id==51;
        SetTextColor(dc,head?RGB(246,253,255):(id==Info?RGB(0,97,99):RGB(27,52,71)));
        SetBkMode(dc,TRANSPARENT);SetBkColor(dc,head?RGB(21,43,64):RGB(244,247,250));
        return (LRESULT)(head?navy:paper);}
    case WM_COMMAND:command(LOWORD(wp),HIWORD(wp));return 0;
    case done:{
        {std::lock_guard<std::mutex> lock(completedLock);if(!completed)return 0;
            current=std::move(*completed);completed.reset();}
        if(!current.demo && !current.turn.empty() && current.mail>=0) sent.remember(current.account,current.mails.at(current.mail).id);
        busy=false;render();return 0;}
    case WM_TIMER:
        if(wp==1 && current.ticket.active() && !busy && IsWindowEnabled(win)){
            auto now=GetTickCount64();
            if(current.ticket.expired(now)){current.ticket.stop();current.info=L"30분이 지나 상태 조회를 종료했습니다.";render();}
            else if(current.ticket.due(now)) run(L"예약한 조회 제목의 본인 메일을 확인하고 있습니다.",pollTicket);
        }else if(wp==1 && current.watch && !busy && IsWindowEnabled(win)){
            if(GetTickCount64()>=current.until){current.watch=false;current.info=L"2시간이 지나 알림 예약을 종료했습니다.";render();}
            else run(L"예약한 대화의 상태를 확인 중입니다.",[](Model& a){snapshot(a,true);});
        }return 0;
    case WM_CLOSE:
        if(busy){set(Info,L"진행 중인 연결이 끝나면 닫아 주세요. Outlook에 확인 창이 있는지 확인하세요.");return 0;}
        if(current.armed() && !confirm(L"상태 예약을 취소하고 창을 닫을까요?"))return 0;
        DestroyWindow(h);return 0;
    case WM_DESTROY:KillTimer(h,1);PostQuitMessage(0);return 0;
    }
    return DefWindowProcW(h,msg,wp,lp);
}
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,LPWSTR,int show) {
    SetProcessDPIAware();
    RECT desk{};SystemParametersInfoW(SPI_GETWORKAREA,0,&desk,0);
    HDC dc=GetDC(nullptr);double dpi=GetDeviceCaps(dc,LOGPIXELSY)/96.;ReleaseDC(nullptr,dc);
    scale=std::max(.65,std::min({dpi,(desk.right-desk.left-24)/820.,(desk.bottom-desk.top-62)/636.}));
    WNDCLASSW wc{};wc.hInstance=instance;wc.lpfnWndProc=proc;wc.lpszClassName=L"DeskLinkApp";
    wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);wc.hIcon=LoadIconW(nullptr,IDI_APPLICATION);
    if(!RegisterClassW(&wc)) return 1;
    DWORD style=WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX|WS_CLIPCHILDREN;
    RECT r{0,0,px(820),px(636)};AdjustWindowRect(&r,style,FALSE);
    int w=r.right-r.left,ht=r.bottom-r.top;
    HWND h=CreateWindowW(wc.lpszClassName,L"DeskLink    |    Outlook + VS Code    ·    0.2",style,
        (desk.left+desk.right-w)/2,(desk.top+desk.bottom-ht)/2,w,ht,nullptr,nullptr,instance,nullptr);
    if(!h)return 2;
    ShowWindow(h,show);UpdateWindow(h);
    MSG m{};
    while(GetMessageW(&m,nullptr,0,0)>0) {
        if(m.message==WM_KEYDOWN && m.wParam==VK_TAB && IsDialogMessageW(h,&m))continue;
        TranslateMessage(&m);DispatchMessageW(&m);
    }
    for(HGDIOBJ obj:{(HGDIOBJ)normal,(HGDIOBJ)bold,(HGDIOBJ)large,(HGDIOBJ)paper,(HGDIOBJ)navy}) DeleteObject(obj);
    return (int)m.wParam;
}
