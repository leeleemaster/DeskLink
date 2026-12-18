#pragma once
#include <string>
#include <string_view>
#include <set>
#include <utility>
namespace bridge::mailpolicy {
using Text = std::wstring;
using View = std::wstring_view;
// Deliberately support a conservative ASCII subset. No display names, address lists,
// control characters, Unicode confusables, or locale-specific case conversion.
inline Text smtp(Text s) {
    auto at = s.find(L'@');
    if (s.size() > 254 || at == Text::npos || at == 0 || at > 64 || at + 1 >= s.size())
        return {};
    for (size_t i = 0; i < s.size(); ++i) {
        wchar_t& c = s[i];
        if (i == at) continue;
        if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
        if ((c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9')) continue;
        if (c == L'.' && i && i + 1 < s.size() && i != at + 1 && i + 1 != at && s[i - 1] != L'.') continue;
        if (i < at && (c == L'_' || c == L'+' || c == L'-')) continue;
        if (i > at + 1 && i + 1 < s.size() && c == L'-' && s[i-1] != L'.' && s[i+1] != L'.') continue;
        return {};
    }
    return s;
}

inline bool validText(View text, bool multiline) {
    for (size_t i = 0; i < text.size(); ++i) {
        auto c = text[i];
        if (multiline && (c == L'\r' || c == L'\n' || c == L'\t')) continue;
        if (c < 0x20 || (c >= 0x7f && c <= 0x9f) || (c >= 0x2028 && c <= 0x202e)
            || (c >= 0x2066 && c <= 0x2069)) return false;
        if (c >= 0xd800 && c <= 0xdbff) {
            if (++i == text.size() || text[i] < 0xdc00 || text[i] > 0xdfff) return false;
        } else if (c >= 0xdc00 && c <= 0xdfff) return false;
    }
    return true;
}

inline bool tagged(View subject) {
    constexpr View marker = L"[DeskLink]";
    return subject.size() <= 255 && subject.substr(0, marker.size()) == marker
        && (subject.size() == marker.size() || subject[marker.size()] == L' ')
        && validText(subject, false);
}

inline bool validId(View id) {
    if (id.size() < 5 || id.size() > 998 || id.front() != L'<' || id.back() != L'>')
        return false;
    const auto at = id.find(L'@');
    if (at == View::npos || at < 2 || at + 2 >= id.size() || id.find(L'@', at+1) != View::npos)
        return false;
    for (auto c : id.substr(1, id.size()-2))
        if (c <= 32 || c >= 127 || c == L'<' || c == L'>') return false;
    return true;
}


// In-memory, per-program-instance ledger. A lost acknowledgment counts as an attempt.
class Attempts {
    std::set<std::pair<Text,Text>> keys;
public:
    bool seen(const Text& account, const Text& messageId) const {
        return keys.count({account,messageId})!=0;
    }
    void remember(const Text& account, const Text& messageId) {
        keys.emplace(account,messageId);
    }
};
}
