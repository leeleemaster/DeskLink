#pragma once

#include <string>
#include <vector>

namespace bridge {

struct Mail {
    std::wstring id, subject, body;
};

struct Account {
    std::wstring smtp;
};

struct DialogMail {
    std::wstring id, body;
    long long sentAt; // UTC Unix milliseconds
};

// Call from a COM-initialized STA. No Outlook objects cross the call boundary.
Account probeOutlook();
std::vector<Mail> recentSelf(const std::wstring& expectedSmtp);
bool hasStatusQuery(const std::wstring& expectedSmtp, const std::wstring& subject);
void previewSelf(const std::wstring& expectedSmtp, const std::wstring& subject,
                 const std::wstring& body);

// A caller with explicit local opt-in can send just one of these status messages.
enum class Brief { idle, running, waiting, failed, unknown };
void sendSelfStatus(const std::wstring& expectedSmtp, Brief state);

// The desktop starts a bounded session and supplies its eight uppercase hex digits.
// The caller owns deduplication across scans and must not retry an uncertain Send.
std::vector<DialogMail> dialogMail(const std::wstring& expectedSmtp, const std::wstring& code,
                                   long long sinceMs);
void sendDialogReply(const std::wstring& expectedSmtp, const std::wstring& code,
                     const std::wstring& reply);

} // namespace bridge
