#include "local.hpp"
#ifdef _WIN32

#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <softpub.h>
#include <winver.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace bridge {
namespace {
using Json = nlohmann::json;
using Bytes = std::string;
using View = std::string_view;
using Wide = std::wstring;
constexpr size_t maxMessage = 32u << 20;
constexpr size_t maxHeader = 16u << 10;
constexpr size_t maxRegistryFile = 512u << 10;
constexpr unsigned ioTimeout = 5000;

[[noreturn]] void fail(const char* what) { throw std::runtime_error(what); }
[[noreturn]] void malformed() { fail("VS Code에서 올바르지 않은 WebSocket 응답을 받았습니다."); }
[[noreturn]] void timeout() { fail("VS Code 응답 시간이 초과되었습니다. 다시 연결하세요."); }
[[noreturn]] void disconnected() { fail("VS Code와의 로컬 연결이 종료되었습니다."); }

struct Close { void operator()(HANDLE h) const noexcept { CloseHandle(h); } };
struct EndFind { void operator()(HANDLE h) const noexcept { FindClose(h); } };
using Handle = std::unique_ptr<void, Close>;
Handle owned(HANDLE h) { return Handle(h == INVALID_HANDLE_VALUE ? nullptr : h); }

void clearBytes(Bytes& s) noexcept {
    if (!s.empty()) SecureZeroMemory(s.data(), s.size());
}
struct Wipe {
    Bytes& data;
    ~Wipe() { clearBytes(data); }
};

template<size_t N>
std::array<BYTE, N> randomBytes() {
    std::array<BYTE, N> result{};
    if (BCryptGenRandom(nullptr, result.data(), N, BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        fail("Windows에서 난수를 생성할 수 없습니다.");
    return result;
}

template<size_t N>
std::array<BYTE, N> digest(LPCWSTR name, View data) {
    std::array<BYTE, N> out{};
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, name, nullptr, 0) < 0)
        fail("Windows 해시 공급자를 사용할 수 없습니다.");
    const auto status = BCryptHash(alg, nullptr, 0,
        reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())),
        static_cast<ULONG>(data.size()), out.data(), N);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (status < 0) fail("연결 정보의 무결성을 확인할 수 없습니다.");
    return out;
}

template<size_t N>
Bytes base64(const std::array<BYTE, N>& input) {
    std::array<char, 4 * ((N+2)/3) + 1> out{};
    DWORD size = static_cast<DWORD>(out.size());
    if (!CryptBinaryToStringA(input.data(), N, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
                              out.data(), &size))
        fail("WebSocket 검증 정보를 생성할 수 없습니다.");
    return out.data();
}

Bytes sha256(View data) {
    static constexpr char hex[] = "0123456789abcdef";
    Bytes result;
    result.reserve(64);
    for (auto b : digest<32>(BCRYPT_SHA256_ALGORITHM, data)) {
        result.push_back(hex[b >> 4]);
        result.push_back(hex[b & 15]);
    }
    return result;
}

Bytes utf8(const Wide& s) {
    const int len = static_cast<int>(s.size());
    const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s.data(), len,
                                      nullptr, 0, nullptr, nullptr);
    if (n <= 0) fail("로컬 사용자 폴더 이름을 확인할 수 없습니다.");
    Bytes out(n, '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s.data(), len,
                             out.data(), n, nullptr, nullptr))
        fail("로컬 사용자 폴더 이름을 확인할 수 없습니다.");
    return out;
}

// Only ordinary local, non-redirected paths under the Stable profile.
// Never follow UNC paths, mapped drives, directory junctions or symbolic links.
bool localPath(const Wide& path, bool directory) {
    if (path.size() < 4 || path.compare(1, 2, L":\\") ||
        path.find_first_of(L":/", 2) != Wide::npos ||
        !((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) ||
        GetDriveTypeW(path.substr(0, 3).c_str()) != DRIVE_FIXED) return false;
    size_t start = 3;
    for (;;) {
        auto end = path.find(L'\\', start);
        auto component = path.substr(start, end - start);
        if (component.empty() || component.back() == L'.' || component.back() == L' ') return false;
        DWORD attrs = GetFileAttributesW(path.substr(0, end).c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
        const bool dir = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (end == Wide::npos) return dir == directory;
        if (!dir) return false;
        start = end + 1;
    }
}

Handle diskFile(const Wide& path) {
    if (!localPath(path, false)) return {};
    auto file = owned(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
        nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!file || GetFileType(file.get()) != FILE_TYPE_DISK ||
        !GetFileInformationByHandle(file.get(), &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) return {};
    Wide finalPath(path.size()+6, 0);
    DWORD n = GetFinalPathNameByHandleW(file.get(), finalPath.data(),
        static_cast<DWORD>(finalPath.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!n || n >= finalPath.size() || _wcsicmp(finalPath.c_str(), (L"\\\\?\\" + path).c_str())) return {};
    return file;
}

bool sameAccount(HANDLE process) {
    struct User {
        alignas(TOKEN_USER) BYTE bytes[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
        bool get(HANDLE p) {
            HANDLE raw = nullptr;
            if (!OpenProcessToken(p, TOKEN_QUERY, &raw)) return false;
            Handle token(raw);
            DWORD size = 0;
            return GetTokenInformation(token.get(), TokenUser, bytes, sizeof(bytes), &size) != 0;
        }
        PSID sid() { return reinterpret_cast<TOKEN_USER*>(bytes)->User.Sid; }
    };
    User self, server;
    return self.get(GetCurrentProcess()) && server.get(process) && EqualSid(self.sid(), server.sid());
}

bool codeProduct(const Wide& path) {
    // Check signed version resources as well as the filename and signer.
    DWORD unused = 0;
    DWORD n = GetFileVersionInfoSizeW(path.c_str(), &unused);
    if (!n || n > (4u << 20)) return false;
    std::vector<BYTE> data(n);
    if (!GetFileVersionInfoW(path.c_str(), 0, n, data.data())) return false;
    void* raw = nullptr;
    UINT size = 0;
    if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", &raw, &size)) return false;
    const auto* pairs = static_cast<const WORD*>(raw);
    for (size_t i = 0; i+1 < size/sizeof(WORD); i+=2) {
        wchar_t key[80]{};
        std::swprintf(key, 80, L"\\StringFileInfo\\%04x%04x\\ProductName",
                      static_cast<unsigned>(pairs[i]), static_cast<unsigned>(pairs[i+1]));
        void* value = nullptr;
        UINT length = 0;
        if (VerQueryValueW(data.data(), key, &value, &length) && length) {
            std::wstring_view name(static_cast<const wchar_t*>(value), length-1);
            if (name == L"Visual Studio Code" || name == L"Microsoft Visual Studio Code") return true;
        }
    }
    return false;
}

bool microsoftCode(HANDLE process) {
    Wide path(32768, L'\0');
    DWORD n = static_cast<DWORD>(path.size());
    if (!QueryFullProcessImageNameW(process, 0, path.data(), &n)) return false;
    path.resize(n);
    if (n < 10 || _wcsicmp(path.c_str()+n-9, L"\\Code.exe")) return false;
    auto image = diskFile(path);
    if (!image) return false;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    WINTRUST_FILE_INFO file{};
    file.cbStruct = sizeof(file);
    file.pcwszFilePath = path.c_str();
    file.hFile = image.get();
    WINTRUST_DATA trust{};
    trust.cbStruct = sizeof(trust);
    trust.dwUIChoice = WTD_UI_NONE;
    trust.fdwRevocationChecks = WTD_REVOKE_NONE;
    trust.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
    trust.dwUnionChoice = WTD_CHOICE_FILE;
    trust.pFile = &file;
    trust.dwStateAction = WTD_STATEACTION_VERIFY;
    bool signedByMicrosoft = false;
    HWND noUI = reinterpret_cast<HWND>(INVALID_HANDLE_VALUE);
    if (WinVerifyTrust(noUI, &action, &trust) == ERROR_SUCCESS && trust.hWVTStateData) {
        auto* data = WTHelperProvDataFromStateData(trust.hWVTStateData);
        auto* signer = data ? WTHelperGetProvSignerFromChain(data, 0, FALSE, 0) : nullptr;
        auto* cert = signer ? WTHelperGetProvCertFromChain(signer, 0) : nullptr;
        wchar_t name[256]{};
        if (cert && cert->pCert &&
            CertGetNameStringW(cert->pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name, 256) > 1)
            signedByMicrosoft = !std::wcscmp(name, L"Microsoft Corporation");
    }
    trust.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(noUI, &action, &trust);
    return signedByMicrosoft && codeProduct(path);
}

Handle editorProcess(DWORD pid) {
    DWORD here = 0, there = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &here) ||
        !ProcessIdToSessionId(pid, &there) || here != there) return {};
    auto process = owned(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid));
    if (!process || !sameAccount(process.get()) || !microsoftCode(process.get()) ||
        WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT) return {};
    return process;
}

// VS Code's LOCAL_ENDPOINT.md: schema 2, editor records only. The opaque
// selection key is the canonical record identity, never a pipe or credential.
View field(const Json& obj, const char* key) {
    auto it = obj.find(key);
    if (it == obj.end() || !it->is_string()) return {};
    return it->get_ref<const Bytes&>();
}

bool base64url(View s, size_t n) {
    return s.size() == n &&
           s.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-_")
           == View::npos;
}

struct Entry {
    Wide key;
    Wide pipe;
    DWORD pid = 0;
    View token;
};

bool validate(const Json& obj, const Wide& filename, const Bytes& profileHash, Entry& result) {
    if (!obj.is_object() || !obj.contains("schemaVersion") || !obj.at("schemaVersion").is_number_unsigned()
        || obj.at("schemaVersion") != 2 || field(obj, "type") != "editor"
        || !obj.contains("pid") || !obj.at("pid").is_number_unsigned()
        || !obj.contains("endpoint") || !obj.at("endpoint").is_object()) return false;
    const auto pid = obj.at("pid").get<uint64_t>();
    const View instance = field(obj, "instanceId");
    const View protocol = field(obj, "protocolVersion");
    const View token = field(obj, "connectionToken");
    const Json& endpoint = obj.at("endpoint");
    const View path = field(endpoint, "path");
    if (!pid || pid > MAXDWORD || !base64url(instance, 22) || !base64url(token, 43) ||
        protocol.empty() || protocol.size() > 64 || field(endpoint, "type") != "socket") return false;
    // Match the published pipe against its profile and instance. Always open
    // the actual published path, never invent or guess a pipe.
    if (path != "\\\\.\\pipe\\vscode-agent-host-" + profileHash + "-" + Bytes(instance)) return false;
    const auto hash = sha256(Bytes("editor\0", 7) + std::to_string(pid) + '\0' + Bytes(instance));
    Wide key(hash.begin(), hash.end());
    if (!filename.empty() && filename != key + L".json") return false;
    result = Entry{std::move(key), Wide(path.begin(), path.end()), static_cast<DWORD>(pid), token};
    return true;
}

struct RegistryData {
    Json data;
    ~RegistryData() {
        auto wipe = [](Json& entry) {
            auto token = entry.find("connectionToken");
            if (token != entry.end() && token->is_string()) clearBytes(token->get_ref<Bytes&>());
        };
        if (data.is_array()) { for (auto& item : data) wipe(item); }
        else wipe(data);
    }
};

template<typename Visit>
void discover(const Wide* selected, Visit visit) {
    wchar_t base[MAX_PATH]{};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_APPDATA | CSIDL_FLAG_DONT_VERIFY, nullptr,
                                SHGFP_TYPE_CURRENT, base))) return;
    const Wide profile = Wide(base) + L"\\Code";
    const Wide root = profile + L"\\agent-host\\local-endpoint";
    const Wide entries = root + L"\\entries";
    if (!localPath(root, true)) return;
    const Bytes profileHash = sha256(utf8(profile));
    std::set<Wide> seen;
    auto inspect = [&](const Wide& path, const Wide& filename) {
        auto file = diskFile(path);
        LARGE_INTEGER size{};
        if (!file || !GetFileSizeEx(file.get(), &size) || size.QuadPart < 2 ||
            static_cast<ULONGLONG>(size.QuadPart) > maxRegistryFile) return false;
        Bytes text(static_cast<size_t>(size.QuadPart), '\0');
        Wipe wipe{text};
        DWORD n = 0;
        if (!ReadFile(file.get(), text.data(), static_cast<DWORD>(text.size()), &n, nullptr)
            || n != text.size()) return false;
        RegistryData records;
        try {
            auto limitDepth = [](int depth, Json::parse_event_t, Json&) {
                if (depth > 12) throw std::length_error("JSON");
                return true;
            };
            records.data = Json::parse(text, limitDepth, false);
        } catch (const std::exception&) { return false; }
        auto accept = [&](const Json& record) {
            Entry entry;
            if (!validate(record, filename, profileHash, entry) ||
                (selected && *selected != entry.key) || !seen.emplace(entry.key).second) return false;
            auto process = editorProcess(entry.pid);
            if (!process) return false;
            return visit(entry, process.get());
        };
        if (!filename.empty()) return accept(records.data);
        if (records.data.is_array())
            for (auto& item : records.data) if (accept(item)) return true;
        return false;
    };
    if (localPath(entries, true)) {
        WIN32_FIND_DATAW found{};
        auto h = FindFirstFileW((entries+L"\\*.json").c_str(), &found);
        if (h != INVALID_HANDLE_VALUE) {
            std::unique_ptr<void, EndFind> search(h);
            do {
                Wide name = found.cFileName;
                if (name.size() != 69 || name.compare(64, 5, L".json") ||
                    name.find_first_not_of(L"0123456789abcdef") != 64) continue;
                if (selected && name.compare(0, 64, *selected)) continue;
                if (inspect(entries+L"\\"+name, name)) return;
            } while (FindNextFileW(h, &found));
        }
    }
    inspect(root+L"\\metadata.json", L"");
}

// RFC 6455 HTTP Upgrade. No negotiated extensions, protocol or compression.
View trim(View s) {
    while (!s.empty() && (s.front()==' ' || s.front()=='\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back()==' ' || s.back()=='\t')) s.remove_suffix(1);
    return s;
}

bool sameASCII(View a, View lower) {
    if (a.size() != lower.size()) return false;
    for (size_t i=0; i < a.size(); ++i) {
        const char c = a[i];
        if (((c >= 'A' && c <= 'Z') ? c + 32 : c) != lower[i]) return false;
    }
    return true;
}

bool includesUpgrade(View value) {
    while (!value.empty()) {
        size_t i = value.find(',');
        if (sameASCII(trim(value.substr(0, i)), "upgrade")) return true;
        if (i == View::npos) break;
        value.remove_prefix(i+1);
    }
    return false;
}

void checkUpgrade(View header, View expected) {
    auto line = [&]() -> View {
        auto n = header.find("\r\n");
        if (n == View::npos) malformed();
        auto result = header.substr(0, n);
        header.remove_prefix(n+2);
        for (unsigned char c : result) if ((c < 32 && c != '\t') || c==127) malformed();
        return result;
    };
    const auto status = line();
    if (status.substr(0, 13) == "HTTP/1.1 403 ")
        fail("VS Code에서 연결 인증을 거부했습니다. 목록을 새로 고치세요.");
    if (status.substr(0, 13) != "HTTP/1.1 101 ") malformed();
    bool upgraded = false, connection = false, accepted = false;
    for (;;) {
        auto h = line();
        if (h.empty()) break;
        const auto sep = h.find(':');
        if (!sep || sep == View::npos) malformed();
        const auto name = h.substr(0, sep);
        const auto value = trim(h.substr(sep + 1));
        if (name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-")
            != View::npos) malformed();
        if (sameASCII(name, "upgrade")) {
            if (upgraded || !sameASCII(value,"websocket")) malformed();
            upgraded = true;
        } else if (sameASCII(name, "connection")) {
            connection = connection || includesUpgrade(value);
        } else if (sameASCII(name, "sec-websocket-accept")) {
            if (accepted || value != expected) malformed();
            accepted = true;
        } else if (sameASCII(name, "sec-websocket-extensions") ||
                   sameASCII(name, "sec-websocket-protocol") || sameASCII(name, "transfer-encoding")) {
            malformed();
        }
    }
    if (!upgraded || !connection || !accepted || !header.empty()) malformed();
}

bool validUtf8(View data) {
    return data.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data.data(),
                                               static_cast<int>(data.size()), nullptr, 0) > 0;
}

using Deadline = ULONGLONG;
DWORD remaining(Deadline deadline) {
    const auto now = GetTickCount64();
    if (now >= deadline) timeout();
    return static_cast<DWORD>(std::min<ULONGLONG>(deadline-now, INFINITE-1));
}

class PipeWire final : public Wire {
    Handle pipe;
    Handle ready;
    std::array<char, 8192> incoming{};
    size_t next = 0, end = 0;

    // One outstanding operation at a time. The event, OVERLAPPED and buffer
    // must all outlive cancellation, even when a completion races the timer.
    DWORD transfer(bool send, char* data, DWORD count, Deadline deadline) {
        const DWORD wait = remaining(deadline);
        OVERLAPPED ov{};
        ov.hEvent = ready.get();
        if (!ResetEvent(ov.hEvent)) disconnected();
        DWORD n = 0;
        BOOL done = send ? WriteFile(pipe.get(), data, count, &n, &ov)
                         : ReadFile(pipe.get(), data, count, &n, &ov);
        if (!done) {
            if (GetLastError() != ERROR_IO_PENDING) disconnected();
            const DWORD result = WaitForSingleObject(ov.hEvent, wait);
            if (result != WAIT_OBJECT_0) {
                CancelIoEx(pipe.get(), &ov);
                GetOverlappedResult(pipe.get(), &ov, &n, TRUE);
                if (result == WAIT_TIMEOUT) timeout();
                disconnected();
            }
            if (!GetOverlappedResult(pipe.get(), &ov, &n, FALSE)) disconnected();
        }
        if (!n || n > count) disconnected();
        return n;
    }

    void sendAll(char* data, size_t size, Deadline deadline) {
        while (size) {
            const auto n = transfer(true, data, static_cast<DWORD>(std::min<size_t>(65536,size)), deadline);
            data += n;
            size -= n;
        }
    }

    void receive(char* out, size_t count, Deadline deadline) {
        while (count) {
            if (next == end) {
                next = 0;
                end = transfer(false, incoming.data(), static_cast<DWORD>(incoming.size()), deadline);
            }
            const auto n = std::min(count, end-next);
            std::memcpy(out, incoming.data()+next, n);
            next += n;
            out += n;
            count -= n;
        }
    }

    unsigned byte(Deadline deadline) {
        char b = 0;
        receive(&b, 1, deadline);
        return static_cast<unsigned char>(b);
    }

    void handshake(View token) {
        auto key = base64(randomBytes<16>());
        auto accept = base64(digest<20>(BCRYPT_SHA1_ALGORITHM, key+"258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
        const auto deadline = GetTickCount64() + ioTimeout;
        {
            Bytes request;
            request.reserve(512);
            Wipe wipe{request};
            request.append("GET /?tkn=").append(token).append(" HTTP/1.1\r\nHost: localhost\r\n"
                "Connection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Key: ")
                .append(key).append("\r\nSec-WebSocket-Version: 13\r\n\r\n");
            sendAll(request.data(), request.size(), deadline);
        }
        Bytes headers;
        while (headers.size() < maxHeader) {
            headers.push_back(static_cast<char>(byte(deadline)));
            if (headers.size() >= 4 && headers.compare(headers.size()-4, 4, "\r\n\r\n") == 0) {
                checkUpgrade(headers, accept);
                return;
            }
        }
        malformed();
    }

    void frame(unsigned opcode, View text, Deadline deadline) {
        if (text.size() > maxMessage || (opcode >= 8 && text.size() > 125)) malformed();
        auto mask = randomBytes<4>();
        std::array<char, 14> header{};
        size_t used = 0;
        header[used++] = static_cast<char>(0x80 | opcode);
        const size_t n = text.size();
        if (n <= 125) header[used++] = static_cast<char>(0x80 | n);
        else {
            const int extra = (n <= 65535 ? 2 : 8);
            header[used++] = static_cast<char>(extra == 2 ? 0xfe : 0xff);
            const uint64_t length = n;
            for (int shift = (extra-1)*8; shift >= 0; shift -= 8)
                header[used++] = static_cast<char>(length >> shift);
        }
        for (auto b : mask) header[used++] = static_cast<char>(b);
        sendAll(header.data(), used, deadline);
        std::array<char, 16384> masked;
        for (size_t offset=0; offset < n;) {
            const auto m = std::min(masked.size(), n-offset);
            for (size_t i=0; i < m; ++i)
                masked[i] = static_cast<char>(static_cast<BYTE>(text[offset+i]) ^ mask[(offset+i)%4]);
            sendAll(masked.data(), m, deadline);
            offset += m;
        }
    }

    Bytes message(Deadline deadline) {
        Bytes out;
        bool fragmented = false;
        for (;;) {
            remaining(deadline);
            const auto first = byte(deadline);
            const auto second = byte(deadline);
            const bool fin = (first & 0x80) != 0;
            const auto op = first & 15;
            if ((first & 0x70) || (second & 0x80)) malformed(); // RSV, masked server frame
            uint64_t n = second;
            if (op >= 8 && (!fin || n > 125)) malformed();
            if (n >= 126) {
                const int extra = (n == 126 ? 2 : 8);
                n = 0;
                for (int i=0; i < extra; ++i) n = (n << 8) | byte(deadline);
                if (n < 126 || (extra == 8 && n <= 65535)) malformed();
            }
            if (op >= 8) {
                Bytes payload(static_cast<size_t>(n), '\0');
                receive(payload.data(), payload.size(), deadline);
                if (op == 8) {
                    if (n == 1) malformed();
                    if (n >= 2) {
                        int code = 256*static_cast<BYTE>(payload[0]) + static_cast<BYTE>(payload[1]);
                        if (!((code >= 1000 && code <= 1014 && code != 1004 && code != 1005 && code != 1006) ||
                              (code >= 3000 && code <= 4999)) || !validUtf8(View(payload).substr(2))) malformed();
                    }
                    frame(8, payload, deadline);
                    disconnected();
                }
                if (op == 9) frame(10, payload, deadline);
                else if (op != 10) malformed();
                continue;
            }
            if (op != (fragmented ? 0u : 1u)) malformed();
            if (n > maxMessage-out.size()) fail("응답이 32MiB를 초과했습니다.");
            const auto offset = out.size();
            out.resize(offset + static_cast<size_t>(n));
            receive(out.data()+offset, static_cast<size_t>(n), deadline);
            if (fin) {
                if (!validUtf8(out)) malformed();
                return out;
            }
            fragmented = true;
        }
    }

public:
    PipeWire(const Entry& entry, HANDLE process) {
        pipe = owned(CreateFileW(entry.pipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
            OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
        ULONG serverPid = 0;
        if (!pipe || GetFileType(pipe.get()) != FILE_TYPE_PIPE ||
            !GetNamedPipeServerProcessId(pipe.get(), &serverPid) || serverPid != entry.pid ||
            GetProcessId(process) != serverPid || WaitForSingleObject(process, 0) != WAIT_TIMEOUT)
            fail("선택한 VS Code 프로세스의 로컬 연결을 확인할 수 없습니다. 목록을 새로 고치세요.");
        ready = owned(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!ready) fail("로컬 통신을 준비할 수 없습니다.");
        handshake(entry.token);
    }

    ~PipeWire() override {
        if (pipe) {
            try { frame(8, View("\x03\xe8",2), GetTickCount64()+100); }
            catch (...) {} // Best-effort normal close.
        }
    }

    void write(const Bytes& text) override {
        if (!pipe) disconnected();
        if (text.size() > maxMessage) fail("요청이 32MiB를 초과했습니다.");
        if (!validUtf8(text)) fail("메시지의 UTF-8 인코딩을 확인하세요.");
        try { frame(1, text, GetTickCount64()+ioTimeout); }
        catch (...) { pipe.reset(); throw; }
    }

    Bytes read(unsigned timeoutMs) override {
        if (!pipe) disconnected();
        try { return message(GetTickCount64()+timeoutMs); }
        catch (...) { pipe.reset(); throw; }
    }
};

} // namespace

std::vector<LocalHost> editorHosts() {
    std::vector<LocalHost> result;
    discover(nullptr, [&](const Entry& entry, HANDLE) {
        result.push_back({L"Visual Studio Code (PID " + std::to_wstring(entry.pid) + L")", entry.key});
        return false;
    });
    std::sort(result.begin(), result.end(), [](const LocalHost& a, const LocalHost& b) {
        return a.label == b.label ? a.key < b.key : a.label < b.label;
    });
    return result;
}

std::unique_ptr<Wire> connectLocal(const LocalHost& selection) {
    std::unique_ptr<Wire> result;
    discover(&selection.key, [&](const Entry& entry, HANDLE process) {
        result = std::make_unique<PipeWire>(entry, process);
        return true;
    });
    if (!result) fail("선택한 VS Code 호스트가 없거나 신원을 확인할 수 없습니다. 목록을 새로 고치세요.");
    return result;
}

} // namespace bridge
#endif
