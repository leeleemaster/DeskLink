#include "mail_policy.hpp"
#include <iostream>
using namespace bridge::mailpolicy;
int main() {
    if(smtp(L"My.Name+app@CORP.example")!=L"my.name+app@corp.example")return 1;
    for(auto s:{L".a@a.com",L"foo@.foo",L"any@-bad",L"a@b@c",L"A B <a@corp.com>",L"a@corp;other@corp",L"b@b..com",L"b@b-."}) if(!smtp(s).empty())return 2;
    if(!tagged(L"[DeskLink]") || !tagged(L"[DeskLink] DB 검토")) return 3;
    for(auto s:{L"Re: [DeskLink] 검토",L"[DeskLink]제목",L"[DeskLink 답변]",L"[DeskLink 상태]",L"[DeskLink 상태조회] 12345678",L"[DeskLink] \u202e",L"[DeskLink]\r\n숨김"})if(tagged(s))return 4;
    if(tagged(L"[DeskLink] "+Text(245,L'가')))return 5;
    if(!validText(L"테스트\n둘\r\n\t셋",true) || validText(L"질문\n",false) || validText(Text(1,wchar_t(0xd801)),true))return 6;
    Text id=L"<m.123@corp.example>",a=L"a@corp.example",b=L"b@corp.example";
    if(!validId(id) || validId(L"<a@b@c>") || validId(L"a@b") || validId(L"<a b@corp>"))return 7;
    Attempts attempts;
    if(attempts.seen(a,id))return 8;
    attempts.remember(a,id);attempts.remember(a,id);
    if(!attempts.seen(a,id) || attempts.seen(b,id) || attempts.seen(a,L"<other@corp.example>"))return 9;
    std::cout<<"PASS: mailbox, tag, length, text, message ID and per-account duplicate guard\n";
}
