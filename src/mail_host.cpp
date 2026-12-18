// One process per explicit DeskLink Mail session. UTF-8 JSON lines over inherited
// pipes. Its protocol cannot specify a mailbox, recipient, executable or file.
#include "dialog.hpp"
#include "outlook.hpp"
#include <nlohmann/json.hpp>
#include <iostream>
#include <memory>
#include <string>
#include <chrono>
#include <utility>
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#include <io.h>
#include <fcntl.h>
#else
// Only for the fake Outlook integration test.
#include <codecvt>
#include <locale>
#endif
namespace {
using namespace bridge;
using namespace bridge::dialog;
using J=nlohmann::json;
using S=std::string;
Stamp wall(){
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}
#ifdef _WIN32
Stamp tick(){return static_cast<Stamp>(GetTickCount64());}
S utf(const W& s) {
    if(s.empty())return {};
    auto n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,s.data(),(int)s.size(),nullptr,0,nullptr,nullptr);
    if(n<=0)throw std::runtime_error("메일의 문자 인코딩을 확인하세요.");
    S result(n,' ');
    if(WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,s.data(),(int)s.size(),result.data(),n,nullptr,nullptr)!=n)
        throw std::runtime_error("UTF-8 변환 오류");
    return result;
}
W wide(const S& s){
    if(s.empty())return {};
    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),(int)s.size(),nullptr,0);
    if(n<=0)throw std::runtime_error("답변의 문자 인코딩을 확인하세요.");
    W result(n,L' ');
    if(MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),(int)s.size(),result.data(),n)!=n)
        throw std::runtime_error("문자열 변환 오류");
    return result;
}
W randomCode(){
    unsigned char bytes[4]{};
    if(BCryptGenRandom(nullptr,bytes,4,BCRYPT_USE_SYSTEM_PREFERRED_RNG)<0)
        throw std::runtime_error("대화 번호를 만들지 못했습니다.");
    W out; constexpr auto digit=L"0123456789ABCDEF";
    for(auto b:bytes){out+=digit[b>>4];out+=digit[b&15];}
    return out;
}
#else
Stamp tick(){return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
S utf(const W& s){return std::wstring_convert<std::codecvt_utf8<wchar_t>>{}.to_bytes(s);}
W wide(const S& s){return std::wstring_convert<std::codecvt_utf8<wchar_t>>{}.from_bytes(s);}
W randomCode(){return L"11AA22BB";}
#endif
[[noreturn]] void invalid(){throw std::runtime_error("대화 연결 상태가 올바르지 않아 중지했습니다.");}
class Host {
    W address,code;
    std::unique_ptr<Session> session;
    bool finished=false;
    enum class Kind { chat, blocked, end };
    Kind kind=Kind::chat;
public:
    bool done()const{return finished;}
    J handle(const J& command){
        if(!command.is_object())invalid();
        auto op=command.at("op").get<S>();
        if(op=="stop"){
            if(session)session->stop();
            finished=true;return {{"ok",true}};
        }
        if(op=="check" && address.empty()){
            // Simulate two turns entirely in memory. No account or COM work.
            Session mock(100000,1);
            std::vector<DialogMail> sample={{L"<a@demo.test>",L"가상 질문",100000},{L"<b@demo.test>",L"후속 질문",100000}};
            int n=0;
            for(int i=1;i<=2;++i){
                auto q=mock.pick(sample,100001,2);
                if(!q||q->sequence!=i)invalid();
                mock.answer(i,L"가상 답변",100002,3,[&](const W&){++n;});
            }
            if(mock.pick(sample,100003,4)||mock.context().size()!=2||n!=2||!validCode(randomCode()))invalid();
            finished=true;
            return {{"ok",true},{"test",true},{"version",2}};
        }
        if(op=="open"&&address.empty()){
            address=probeOutlook().smtp;
            code=randomCode();
            if(address.empty()||!validCode(code))invalid();
            return {{"ok",true},{"version",2},{"account",utf(address)},{"subject",utf(L"[DeskLink 대화] "+code)}};
        }
        if(op=="arm"&&!session&&!address.empty()){
            auto minutes=command.at("minutes").get<int>();
            if(minutes!=15 && minutes!=30 && minutes!=60)invalid();
            if(probeOutlook().smtp!=address)invalid();
            session=std::make_unique<Session>(wall(),tick(),minutes);
            return {{"ok",true}};
        }
        if(!session||!session->live(wall(),tick()))throw std::runtime_error("자동 대화가 만료됐습니다.");
        if(op=="poll"){
            auto rows=dialogMail(address,code,session->sinceMs());
            auto p=session->pick(rows,wall(),tick());
            if(!p)return {{"ok",true},{"turn",0}};
            kind=sensitive(p->text)?Kind::blocked:(p->text==L"대화종료"?Kind::end:Kind::chat);
            J history=J::array();
            if(kind==Kind::chat){
                for(auto& e:session->context())history.push_back({{"user",utf(e.user)},{"assistant",utf(e.assistant)}});
            }
            return {{"ok",true},{"turn",p->sequence},{"fixed",kind!=Kind::chat},
                {"question",kind==Kind::chat?utf(p->text):""},{"history",std::move(history)}};
        }
        if(op=="answer"){
            int n=command.at("turn").get<int>();
            W response;
            if(kind==Kind::blocked)response=L"키나 인증 정보로 보이는 항목이 있어 모델로 보내지 않았습니다. 해당 부분을 지우고 새 메일로 질문하세요.";
            else if(kind==Kind::end)response=L"PC에서 자동 대화를 종료했습니다. 다시 사용하려면 VS Code에서 시작하세요.";
            else {
                response=wide(command.at("text").get<S>());
                if(sensitive(response))response=L"민감한 정보로 보이는 부분이 있어 답변을 생략했습니다.";
            }
            session->answer(n,std::move(response),wall(),tick(),[&](const W& reply){
                sendDialogReply(address,code,reply);
            });
            finished=kind==Kind::end || session->count()>=Session::maxTurns;
            return {{"ok",true},{"sent",n},{"done",finished}};
        }
        invalid();
    }
};
void emit(const J& reply){std::cout<<reply.dump(-1,' ',false,J::error_handler_t::replace)<<'\n'<<std::flush;}
int run(){
    Host host;
    while(!host.done() && std::cin && std::cout){
        S line;char c=0;
        while(std::cin.get(c)&&c!='\n'){
            if(line.size()>=65536)invalid();
            line+=c;
        }
        if(!std::cin)return 0;
        auto j=J::parse(line,[](int depth,J::parse_event_t,J&){if(depth>4)invalid();return true;},false);
        if(j.is_discarded())invalid();
        emit(host.handle(j));
    }
    return 0;
}
}
int main(){
#ifdef _WIN32
    if(GetFileType(GetStdHandle(STD_INPUT_HANDLE))!=FILE_TYPE_PIPE ||
       GetFileType(GetStdHandle(STD_OUTPUT_HANDLE))!=FILE_TYPE_PIPE)return 2;
    _setmode(_fileno(stdin),_O_BINARY);_setmode(_fileno(stdout),_O_BINARY);
    if(FAILED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED)))return 3;
#endif
    int rc=1;
    try{rc=run();}
    catch(const J::exception&){emit({{"ok",false},{"error","대화 데이터 형식을 확인하세요."}});}
    catch(const std::runtime_error& e){emit({{"ok",false},{"error",e.what()}});}
    catch(...){emit({{"ok",false},{"error","대화 연결을 중지했습니다."}});}
#ifdef _WIN32
    CoUninitialize();
#endif
    return rc;
}
