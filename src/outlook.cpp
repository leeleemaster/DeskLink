#include "outlook.hpp"
#include "mail_policy.hpp"
#include "ticket.hpp"

#include <windows.h>
#include <oleauto.h>

#include <algorithm>
#include <cstdio>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace bridge {
namespace {

using namespace mailpolicy;
using Object = std::shared_ptr<IDispatch>;
constexpr long inboxFolder = 6, sentFolder = 5, mailClass = 43, mailType = 0;
constexpr long toRecipient = 1, textFormat = 1;
constexpr long inboxLimit = 60, sentLimit = 120;
constexpr size_t bodyLimit = 16384;
constexpr HRESULT missingProperty = static_cast<HRESULT>(0x8004010Fu);

class ComError final : public std::runtime_error {
    static std::string explain(HRESULT hr) {
        const char* reason = "클래식 Outlook과 연결할 수 없습니다. 계정과 메일 동기화 상태를 확인해 주세요.";
        if (hr == E_ACCESSDENIED || hr == E_ABORT || hr == static_cast<HRESULT>(0x80040102u))
            reason = "Outlook이 접근을 허용하지 않았거나 지원하지 않는 기능입니다. 회사 정책을 확인해 주세요.";
        if (hr == RPC_E_CALL_REJECTED || hr == RPC_E_SERVERCALL_RETRYLATER)
            reason = "Outlook이 다른 작업을 처리하고 있습니다. 대화 상자를 닫고 다시 시도해 주세요.";
        char code[24];
        std::snprintf(code, sizeof code, " (0x%08lX)", static_cast<unsigned long>(hr));
        return std::string(reason) + code;
    }
public:
    HRESULT code;
    explicit ComError(HRESULT hr) : std::runtime_error(explain(hr)), code(hr) {}
};

void check(HRESULT hr) {
    if (FAILED(hr)) throw ComError(hr);
}

template<class T> struct Release {
    void operator()(T* p) const noexcept { if (p) p->Release(); }
};

Object dispatch(IUnknown* p) {
    if (!p) return {};
    IDispatch* ptr = nullptr;
    check(p->QueryInterface(IID_IDispatch, reinterpret_cast<void**>(&ptr)));
    return Object(ptr, Release<IDispatch>{});
}

// All input arguments own their BSTR or object reference for the whole call.
struct Value {
    VARIANT v{};

    Value() noexcept = default;
    Value(const Value&) = delete;
    Value& operator=(const Value&) = delete;
    Value(Value&& other) noexcept : v(other.v) { VariantInit(&other.v); }
    ~Value() { VariantClear(&v); }

    explicit Value(long n) { v.vt = VT_I4; v.lVal = n; }
    explicit Value(bool b) { v.vt = VT_BOOL; v.boolVal = b ? VARIANT_TRUE : VARIANT_FALSE; }
    explicit Value(View s) {
        if (s.size() > std::numeric_limits<UINT>::max()) throw ComError(E_INVALIDARG);
        v.vt = VT_BSTR;
        v.bstrVal = SysAllocStringLen(s.data(), static_cast<UINT>(s.size()));
        if (!v.bstrVal) throw std::bad_alloc();
    }
    explicit Value(const Object& o) {
        if (!o) throw ComError(E_POINTER);
        v.vt = VT_DISPATCH;
        v.pdispVal = o.get();
        v.pdispVal->AddRef();
    }

    Object object() const {
        if (v.vt == VT_EMPTY || v.vt == VT_NULL) return {};
        if (v.vt == VT_DISPATCH) return dispatch(v.pdispVal);
        if (v.vt == VT_UNKNOWN) return dispatch(v.punkVal);
        throw ComError(DISP_E_TYPEMISMATCH);
    }
    long number() const {
        if (v.vt == VT_I4) return v.lVal;
        if (v.vt == VT_INT) return v.intVal;
        if (v.vt == VT_I2) return v.iVal;
        throw ComError(DISP_E_TYPEMISMATCH);
    }
    bool yes() const { return v.vt == VT_BOOL && v.boolVal == VARIANT_TRUE; }
    Text text() const {
        if (v.vt == VT_EMPTY || v.vt == VT_NULL) return {};
        if (v.vt != VT_BSTR) throw ComError(DISP_E_TYPEMISMATCH);
        return v.bstrVal ? Text(v.bstrVal, SysStringLen(v.bstrVal)) : Text{};
    }
};

struct ExceptionInfo {
    EXCEPINFO e{};
    ~ExceptionInfo() {
        SysFreeString(e.bstrSource);
        SysFreeString(e.bstrDescription);
        SysFreeString(e.bstrHelpFile);
    }
};

Value invoke(const Object& obj, const wchar_t* name, WORD kind,
             const Value* first = nullptr, const Value* second = nullptr) {
    if (!obj) throw ComError(E_POINTER);
    DISPID id;
    auto key = const_cast<LPOLESTR>(name);
    check(obj->GetIDsOfNames(IID_NULL, &key, 1, LOCALE_USER_DEFAULT, &id));

    // IDispatch takes arguments in reverse order. These are borrowed, never cleared here.
    VARIANTARG args[2]{};
    DISPPARAMS params{};
    if (second) args[params.cArgs++] = second->v;
    if (first) args[params.cArgs++] = first->v;
    if (params.cArgs) params.rgvarg = args;
    DISPID setter = DISPID_PROPERTYPUT;
    if (kind & (DISPATCH_PROPERTYPUT | DISPATCH_PROPERTYPUTREF)) {
        params.cNamedArgs = 1;
        params.rgdispidNamedArgs = &setter;
    }
    Value result;
    ExceptionInfo error;
    HRESULT hr = obj->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, kind, &params,
                             params.cNamedArgs ? nullptr : &result.v, &error.e, nullptr);
    if (hr == DISP_E_EXCEPTION) {
        if (error.e.pfnDeferredFillIn) error.e.pfnDeferredFillIn(&error.e);
        if (FAILED(error.e.scode)) hr = error.e.scode;
    }
    check(hr);
    return result;
}

Value get(const Object& obj, const wchar_t* key) {
    return invoke(obj, key, DISPATCH_PROPERTYGET);
}
Value call(const Object& obj, const wchar_t* key, const Value& arg) {
    return invoke(obj, key, DISPATCH_METHOD, &arg);
}
void put(const Object& obj, const wchar_t* key, const Value& val) {
    invoke(obj, key, val.v.vt == VT_DISPATCH ? DISPATCH_PROPERTYPUTREF : DISPATCH_PROPERTYPUT, &val);
}
Object atIndex(const Object& collection, long index) {
    Value key(index);
    return invoke(collection, L"Item", DISPATCH_METHOD | DISPATCH_PROPERTYGET, &key).object();
}
Text property(const Object& accessor, const wchar_t* tag) {
    const Text schema = Text(L"http://schemas.microsoft.com/mapi/proptag/") + tag;
    try {
        return call(accessor, L"GetProperty", Value(schema)).text();
    } catch (const ComError& e) {
        if (e.code == missingProperty) return {};
        throw;
    }
}

Object runningOutlook() {
    // Outlook.Application. Access only the Running Object Table of this Windows session.
    static constexpr CLSID outlookId =
        {0x0006F03A, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
    IUnknown* raw = nullptr;
    HRESULT hr = GetActiveObject(outlookId, nullptr, &raw);
    std::unique_ptr<IUnknown, Release<IUnknown>> active(raw);
    if (hr == MK_E_UNAVAILABLE || (SUCCEEDED(hr) && !raw))
        throw std::runtime_error("클래식 Outlook을 같은 Windows 사용자로 열고 받은 편지함이 표시되면 다시 시도해 주세요. 새 Outlook은 지원하지 않습니다.");
    check(hr);
    return dispatch(active.get());
}

Text address(const Object& entry) {
    if (!entry) return {};
    auto kind = get(entry, L"Type").text();
    if (kind == L"SMTP") return smtp(get(entry, L"Address").text());
    if (kind != L"EX") return {};
    auto user = invoke(entry, L"GetExchangeUser", DISPATCH_METHOD).object();
    return user ? smtp(get(user, L"PrimarySmtpAddress").text()) : Text{};
}

struct Profile {
    Object app, session, inbox, account;
    Text storeId, email;
};

Profile connect(const Text* expected) {
    Profile p;
    p.app = runningOutlook();
    p.session = get(p.app, L"Session").object();
    p.inbox = call(p.session, L"GetDefaultFolder", Value(inboxFolder)).object();
    p.storeId = get(p.inbox, L"StoreID").text();
    if (p.storeId.empty()) throw std::runtime_error("기본 받은 편지함의 저장소를 확인할 수 없습니다.");
    auto accounts = get(p.session, L"Accounts").object();
    auto count = get(accounts, L"Count").number();
    for (long i = 1; i <= count; ++i) {
        auto account = atIndex(accounts, i);
        auto store = get(account, L"DeliveryStore").object();
        if (!store || get(store, L"StoreID").text() != p.storeId) continue;
        if (p.account)
            throw std::runtime_error("여러 계정이 기본 받은 편지함을 공유하여 본인 계정을 특정할 수 없습니다.");
        p.account = account;
    }
    if (!p.account) throw std::runtime_error("기본 받은 편지함에 연결된 Outlook 계정을 찾을 수 없습니다.");
    p.email = smtp(get(p.account, L"SmtpAddress").text());
    auto user = get(p.account, L"CurrentUser").object();
    if (p.email.empty() || !user || address(get(user, L"AddressEntry").object()) != p.email)
        throw std::runtime_error("Outlook 계정과 기본 SMTP 주소가 일치하는지 확인할 수 없습니다.");
    if (expected && smtp(*expected) != p.email)
        throw std::runtime_error("현재 Outlook 기본 계정이 선택한 계정과 다릅니다. 계정을 다시 확인해 주세요.");
    return p;
}

bool onlyToSelf(const Object& mail, const Text& self) {
    auto recipients = get(mail, L"Recipients").object();
    if (get(recipients, L"Count").number() != 1) return false;
    auto r = atIndex(recipients, 1);
    return get(r, L"Type").number() == toRecipient && get(r, L"Resolved").yes()
        && address(get(r, L"AddressEntry").object()) == self;
}

bool eligible(const Object& mail, const Object& props, const Text& self, bool inInbox) {
    const long bytes = get(mail, L"Size").number();
    if (bytes < 1 || bytes > 2 * 1024 * 1024
        || get(get(mail, L"Attachments").object(), L"Count").number() != 0)
        return false;
    // Subject prefix, In-Reply-To and References. No replies, forwards or threaded copies.
    if (!property(props, L"0x003D001F").empty() || !property(props, L"0x1042001F").empty()
        || !property(props, L"0x1039001F").empty()) return false;

    if (inInbox) {
        const auto type = get(mail, L"SenderEmailType").text();
        if (type == L"EX") {
            if (address(get(mail, L"Sender").object()) != self) return false;
        } else if (type != L"SMTP" || smtp(get(mail, L"SenderEmailAddress").text()) != self) {
            return false;
        }
    } else if (!get(mail, L"Sent").yes()) return false;
    // PR_SENDER_SMTP_ADDRESS and PR_SENT_REPRESENTING_SMTP_ADDRESS, when present.
    for (auto tag : {L"0x5D01001F", L"0x5D02001F"}) {
        const auto value = property(props, tag);
        if (!value.empty() && smtp(value) != self) return false;
    }
    return onlyToSelf(mail, self);
}

template<class F>
void scan(const Object& folder, const wchar_t* dateColumn, long limit, F visit, const Text& exact = {}) {
    auto items = get(folder, L"Items").object();
    Value key{View(dateColumn)}, descending(true);
    invoke(items, L"Sort", DISPATCH_METHOD, &key, &descending);
    const auto count = std::min(limit, get(items, L"Count").number());
    for (long i = 1; i <= count; ++i) {
        try {
            auto item = atIndex(items, i);
            if (!item || get(item, L"Class").number() != mailClass) continue;
            Text subject = get(item, L"Subject").text();
            if ((exact.empty() ? !tagged(subject) : subject!=exact) || get(item, L"MessageClass").text() != L"IPM.Note") continue;
            auto props = get(item, L"PropertyAccessor").object();
            Text id = property(props, L"0x1035001F"); // PR_INTERNET_MESSAGE_ID
            if (validId(id)) visit(item, props, id, subject);
        } catch (const ComError& e) {
            // The store can update while we iterate. Never suppress an access denial.
            if (e.code != missingProperty && e.code != DISP_E_BADINDEX) throw;
        }
    }
}

Object newSelfMail(const Profile& p, const Text& subject, const Text& body) {
    auto draft = call(p.app, L"CreateItem", Value(mailType)).object();
    put(draft, L"SendUsingAccount", Value(p.account));
    put(draft, L"BodyFormat", Value(textFormat));
    put(draft, L"Subject", Value(subject));
    put(draft, L"Body", Value(body));
    auto recipients = get(draft, L"Recipients").object();
    auto peer = call(recipients, L"Add", Value(p.email)).object();
    put(peer, L"Type", Value(toRecipient));
    if (!invoke(recipients, L"ResolveAll", DISPATCH_METHOD).yes() || !onlyToSelf(draft, p.email))
        throw std::runtime_error("받는 사람이 본인 한 명인지 확인되지 않아 작업을 중단했습니다.");
    auto sender = get(draft, L"SendUsingAccount").object();
    if (!sender || smtp(get(sender, L"SmtpAddress").text()) != p.email
        || get(get(sender, L"DeliveryStore").object(), L"StoreID").text() != p.storeId)
        throw std::runtime_error("메일의 보내는 계정이 일치하지 않습니다.");
    return draft;
}

Text statusText(Brief state) {
    switch (state) {
        case Brief::idle:    return L"대기 중";
        case Brief::running: return L"진행 중";
        case Brief::waiting: return L"입력 필요";
        case Brief::failed:  return L"오류";
        case Brief::unknown: return L"상태 미확인";
    }
    throw std::runtime_error("선택한 상태가 유효하지 않습니다.");
}

void requireDialogCode(View code) {
    if (code.size() != 8 || code.find_first_not_of(L"0123456789ABCDEF") != View::npos)
        throw std::runtime_error("메일 대화 번호가 유효하지 않습니다.");
}

long long unixMillis(FILETIME time) {
    ULARGE_INTEGER ticks{};
    ticks.HighPart = time.dwHighDateTime;
    ticks.LowPart = time.dwLowDateTime;
    return static_cast<long long>(ticks.QuadPart / 10000ULL) - 11644473600000LL;
}

// MailItem.SentOn is a local OLE DATE. Reject unconvertible timestamps.
long long sentMillis(const Object& item) {
    auto date = get(item, L"SentOn");
    SYSTEMTIME local{}, utc{};
    FILETIME result{};
    if (date.v.vt != VT_DATE || !VariantTimeToSystemTime(date.v.date, &local)
        || !TzSpecificLocalTimeToSystemTime(nullptr, &local, &utc)
        || !SystemTimeToFileTime(&utc, &result))
        return -1;
    return unixMillis(result);
}

Text mailLines(View s) {
    Text result;
    result.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'\r' || s[i] == L'\n') {
            result += L"\r\n";
            if (s[i] == L'\r' && i + 1 < s.size() && s[i+1] == L'\n') ++i;
        } else result += s[i];
    }
    return result;
}

} // namespace

Account probeOutlook() {
    return {connect(nullptr).email};
}

std::vector<Mail> recentSelf(const std::wstring& expectedSmtp) {
    auto p = connect(&expectedSmtp);
    std::map<Text, Text> pending;
    scan(p.inbox, L"[ReceivedTime]", inboxLimit,
         [&](const Object& item, const Object& props, const Text& id, const Text& subject) {
             if (eligible(item, props, p.email, true)) pending.emplace(id, subject);
         });

    if (pending.empty()) return {};
    auto sent = call(p.session, L"GetDefaultFolder", Value(sentFolder)).object();
    if (!sent || get(sent, L"StoreID").text() != p.storeId)
        throw std::runtime_error("같은 계정의 기본 보낸 편지함을 확인할 수 없습니다.");
    std::vector<Mail> messages;
    scan(sent, L"[SentOn]", sentLimit,
         [&](const Object& item, const Object& props, const Text& id, const Text& subject) {
             auto it = pending.find(id);
             if (it == pending.end() || it->second != subject || !eligible(item, props, p.email, false))
                 return;
             // Never read a body from the inbox. A matching sent copy is mandatory,
             // and only that copy supplies the text. Message-ID is not a credential.
             auto text = get(item, L"Body").text();
             if (text.size() > bodyLimit || !validText(text, true)) return;
             messages.push_back({id, subject, std::move(text)});
             pending.erase(it);
         });
    return messages;
}

bool hasStatusQuery(const std::wstring& expectedSmtp, const std::wstring& requested) {
    if (!Ticket::valid(requested)) return false;
    auto p = connect(&expectedSmtp);
    std::map<Text,bool> ids;
    scan(p.inbox, L"[ReceivedTime]", inboxLimit,
         [&](const Object& item, const Object& props, const Text& id, const Text&) {
             if (eligible(item, props, p.email, true)) ids.emplace(id,true);
         }, requested);
    if (ids.empty()) return false;
    auto sent = call(p.session, L"GetDefaultFolder", Value(sentFolder)).object();
    if (!sent || get(sent, L"StoreID").text() != p.storeId)
        throw std::runtime_error("같은 계정의 보낸 편지함을 확인할 수 없습니다.");
    bool found=false;
    scan(sent, L"[SentOn]", sentLimit,
         [&](const Object& item, const Object& props, const Text& id, const Text&) {
             if(ids.count(id) && eligible(item, props, p.email, false)) found=true;
         }, requested);
    return found;
}

void previewSelf(const std::wstring& expectedSmtp, const std::wstring& subject,
                 const std::wstring& body) {
    if (subject.empty() || subject.size() > 255 || !validText(subject, false)
        || body.size() > 1024 * 1024 || !validText(body, true))
        throw std::runtime_error("미리 보기 제목 또는 본문의 길이와 문자를 확인해 주세요.");
    auto p = connect(&expectedSmtp);
    auto draft = newSelfMail(p, subject, body);
    call(draft, L"Display", Value(false));
}

// This path does not consult any incoming mail or use editable text from the UI.
void sendSelfStatus(const std::wstring& expectedSmtp, Brief state) {
    const Text subject = L"[DeskLink 상태]";
    const Text body = statusText(state);
    auto p = connect(&expectedSmtp);
    auto draft = newSelfMail(p, subject, body);
    const auto actual = get(draft, L"Body").text();
    if ((actual != body && actual != body + L"\r\n")
        || get(draft, L"Subject").text() != subject
        || get(draft, L"BodyFormat").number() != textFormat
        || get(draft, L"MessageClass").text() != L"IPM.Note"
        || get(get(draft, L"Attachments").object(), L"Count").number() != 0
        || !onlyToSelf(draft, p.email))
        throw std::runtime_error("상태 알림의 받는 사람이나 내용이 변경되어 발송을 중단했습니다.");
    try {
        invoke(draft, L"Send", DISPATCH_METHOD);
    } catch (const ComError& e) {
        throw std::runtime_error(std::string("상태 알림의 발송 여부를 확인하지 못했습니다. Outlook을 확인해 주세요. ") + e.what());
    }
}

std::vector<DialogMail> dialogMail(const std::wstring& expectedSmtp, const std::wstring& code,
                                   long long sinceMs) {
    requireDialogCode(code);
    if (sinceMs <= 0) throw std::runtime_error("대화 시작 시각이 유효하지 않습니다.");
    // Outlook timestamps may be rounded to whole seconds.
    const long long earliest = sinceMs - sinceMs % 1000;
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const long long latest = unixMillis(now) + 1000;
    const Text request = L"[DeskLink 대화] " + code;
    auto p = connect(&expectedSmtp);
    std::set<Text> pending;
    scan(p.inbox, L"[ReceivedTime]", inboxLimit,
         [&](const Object& item, const Object& props, const Text& id, const Text&) {
             if (eligible(item, props, p.email, true)) pending.insert(id);
         }, request);
    if (pending.empty()) return {};
    auto sent = call(p.session, L"GetDefaultFolder", Value(sentFolder)).object();
    if (!sent || get(sent, L"StoreID").text() != p.storeId)
        throw std::runtime_error("같은 계정의 보낸 편지함을 확인할 수 없습니다.");
    std::vector<DialogMail> messages;
    scan(sent, L"[SentOn]", sentLimit,
         [&](const Object& item, const Object& props, const Text& id, const Text&) {
             if (!pending.count(id) || !eligible(item, props, p.email, false)) return;
             const auto when = sentMillis(item);
             if (when < earliest || when > latest) return;
             // Body is Outlook's plain-text representation, including for mobile HTML mail.
             // Neither HTMLBody nor any body from the inbox is ever read here.
             auto body = get(item, L"Body").text();
             if (body.size() > 4000 || !validText(body, true)
                 || body.find_first_not_of(L" \t\r\n") == Text::npos) return;
             messages.push_back({id, std::move(body), when});
             pending.erase(id);
         }, request);
    std::sort(messages.begin(), messages.end(), [](const DialogMail& a, const DialogMail& b) {
        return a.sentAt == b.sentAt ? a.id < b.id : a.sentAt < b.sentAt;
    });
    return messages;
}

void sendDialogReply(const std::wstring& expectedSmtp, const std::wstring& code,
                     const std::wstring& reply) {
    requireDialogCode(code);
    if (reply.size() > bodyLimit || !validText(reply, true)
        || reply.find_first_not_of(L" \t\r\n") == Text::npos)
        throw std::runtime_error("메일 답변이 비었거나 허용 길이 또는 문자 범위를 벗어났습니다.");
    const Text subject = L"[DeskLink 답변] " + code;
    const Text body = mailLines(reply);
    auto p = connect(&expectedSmtp);
    // Start a fresh plain-text message. No address or routing information is copied
    // from a request, its Reply-To header, or the generated text.
    auto draft = newSelfMail(p, subject, body);
    const auto actual = mailLines(get(draft, L"Body").text());
    auto sender = get(draft, L"SendUsingAccount").object();
    if ((actual != body && actual != body + L"\r\n")
        || get(draft, L"Subject").text() != subject
        || get(draft, L"BodyFormat").number() != textFormat
        || get(draft, L"MessageClass").text() != L"IPM.Note"
        || get(get(draft, L"Attachments").object(), L"Count").number() != 0
        || !sender || smtp(get(sender, L"SmtpAddress").text()) != p.email
        || get(get(sender, L"DeliveryStore").object(), L"StoreID").text() != p.storeId
        || !onlyToSelf(draft, p.email))
        throw std::runtime_error("메일 답변의 발신 계정, 수신자 또는 본문 검증에 실패했습니다.");
    try {
        invoke(draft, L"Send", DISPATCH_METHOD);
    } catch (const ComError& e) {
        throw std::runtime_error(std::string("답변 발송 여부를 확인하지 못했습니다. 자동 재시도하지 마세요. ") + e.what());
    }
}

} // namespace bridge
