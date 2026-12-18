// Offline Agent Host Protocol checks. This executable has no real transport.
#include "ahp.hpp"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <deque>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using Json = nlohmann::json;
using std::string;
constexpr auto root = "ahp-root://";
constexpr auto session = "copilot:/one";
constexpr auto chat = "ahp-chat:/abc";
constexpr auto other = "ahp-chat:/other";
constexpr auto client = "desklink-test-client";
constexpr auto turn = "desklink-test-turn";
constexpr auto now = "2026-12-17T09:10:11.000Z";
constexpr auto prompt = "DB 연결 구조를 설명해 주세요.\n두 번째 줄도 확인해 주세요.";

void require(bool ok, const string& message) {
    if (!ok) throw std::logic_error(message);
}

Json summary(const string& uri, const string& provider, int status) {
    return {{"resource",uri},{"title","DB 작업"},{"provider",provider},{"status",status},
            {"createdAt",now},{"modifiedAt",now}};
}

Json message(const string& text) {
    return {{"text",text},{"origin",{{"kind","user"}}}};
}

Json completed(const string& id, const string& text) {
    return {{"id",id},{"state","complete"},{"message",message("question")},
            {"responseParts",Json::array({{{"kind","markdown"},{"id","part"},{"content",text}}})}};
}

enum class Ack { ok, silent, wrongClient, wrongSeq, wrongChat, wrongTurn, failedWrite, rejected };

struct FakeWire final : bridge::Wire {
    Json listing = Json::array({summary(session, "copilot", 33),
                                summary("copilot:/old", "copilot", 97),
                                summary("claude:/one", "claude", 1)});
    Json sessionState = {{"provider","copilot"},{"title","DB 작업"},{"status",33},
                         {"lifecycle","ready"},{"defaultChat",chat},
                         {"activeClients",Json::array()},
                         {"chats",Json::array({{{"resource",chat},{"title","세션 대화"},{"status",33}}})}};
    Json chatState = {{"resource",chat},{"title","세션 대화"},{"status",33},{"turns",Json::array()}};
    string protocol = "1.1.0";
    Ack ack = Ack::ok;
    bool dropInit = false, offerTool = false, declinedTool = false, wrongSnapshot = false;
    bool initialized = false;
    int dispatches = 0;
    int subscriptions = 0;
    int timeouts = 0;
    std::deque<Json> incoming;

    void response(const Json& req, const Json& result) {
        incoming.push_back({{"jsonrpc","2.0"},{"id",req.at("id")},{"result",result}});
    }
    void write(const string& bytes) override {
        const Json req = Json::parse(bytes);
        require(req.at("jsonrpc") == "2.0", "Expected JSON-RPC 2.0");
        if (req.contains("error")) {
            require(offerTool && req.at("id") == "tool-1" &&
                    req.at("error").at("code") == -32601 && !req.contains("result"),
                    "Host tool requests should be declined");
            declinedTool = true;
            return;
        }
        const auto& p = req.at("params");
        const auto& method = req.at("method");
        const auto& target = p.at("channel");
        if (method == "initialize") {
            require(!initialized && target == root, "Unexpected initialization channel or retry");
            require(p.at("clientId") == client, "Client ID changed");
            const auto& versions = p.at("protocolVersions");
            require(std::find(versions.begin(), versions.end(), "1.1.0") != versions.end(),
                    "Expected supported protocol in handshake");
            initialized = true;
            if (!dropInit)
                response(req, {{"protocolVersion",protocol},{"serverSeq",1},{"snapshots",Json::array()}});
            return;
        }
        require(initialized, "Initialization must precede all other operations");
        if (method == "listSessions") {
            require(target == root, "Session list channel must be the root");
            response(req, {{"items",listing}});
            return;
        }
        if (method == "subscribe") {
            ++subscriptions;
            require(target == session || target == chat, "Subscription went to another channel");
            if(target==session) require(!p.contains("view"), "Unexpected view on session");
            else {
                auto limit=p.at("view").at("turns").get<int>();
                require(limit==1 || limit==16,"A chat subscription should request a limited history");
            }
            const auto& state = target == session ? sessionState : chatState;
            const Json resource = wrongSnapshot && target == chat ? Json(other) : target;
            response(req, {{"snapshot",{{"resource",resource},{"state",state},{"fromSeq",1}}}});
            return;
        }

        require(method == "dispatchAction", "Unexpected method: " + method.dump());
        ++dispatches;
        require(!req.contains("id") && target == chat && p.at("clientSeq") == 1,
                "Expected one notification on the chosen chat");
        const auto& a = p.at("action");
        require(a.at("type") == "chat/turnStarted" && a.at("turnId") == turn,
                "Only the requested user turn may be submitted");
        require(a.at("message").at("text") == prompt &&
                a.at("message").at("origin").at("kind") == "user", "User text or origin changed");
        require(!a.at("message").contains("attachments"), "Unexpected attached context");
        if (ack == Ack::silent) return;
        if (ack == Ack::failedWrite) throw std::runtime_error("Simulated disconnect during write");

        Json body = {{"channel",chat},{"serverSeq",2},
                     {"origin",{{"clientId",client},{"clientSeq",1}}},{"action",a}};
        if (ack == Ack::wrongClient) body["origin"]["clientId"] = "another-client";
        if (ack == Ack::wrongSeq) body["origin"]["clientSeq"] = 9;
        if (ack == Ack::wrongChat) body["channel"] = other;
        if (ack == Ack::wrongTurn) body["action"]["turnId"] = "another-turn";
        if (ack == Ack::rejected) body["rejectionReason"] = "busy";
        if (offerTool)
            incoming.push_back({{"jsonrpc","2.0"},{"id","tool-1"},{"method","runTool"},
                                {"params",{{"channel",chat}}}});
        incoming.push_back({{"jsonrpc","2.0"},{"method","action"},{"params",body}});
    }
    string read(unsigned timeoutMs) override {
        require(timeoutMs != 0, "Unbounded read");
        if (incoming.empty()) {
            ++timeouts;
            throw std::runtime_error("Simulated response timeout");
        }
        auto value = incoming.front().dump();
        incoming.pop_front();
        return value;
    }
};

void rejectSubmission(FakeWire& fake, bool mayHaveSent, const string& reason,
                      const string& selectedChat = chat) {
    bool attempted = false, refused = false;
    try {
        bridge::submit(fake, client, session, selectedChat, turn, now, prompt, attempted);
    } catch (const std::runtime_error&) {
        refused = true;
    }
    require(refused, reason + ": submission succeeded");
    require(attempted == mayHaveSent, reason + ": unsafe retry flag");
    require(fake.dispatches == (mayHaveSent ? 1 : 0), reason + ": wrong dispatch count");
}

void sessionList() {
    FakeWire fake;
    fake.listing.push_back(summary(session, "copilot", 1));
    auto items = bridge::listCopilot(fake, client);
    require(items.size() == 1 && items.front().uri == session &&
            items.front().title == "DB 작업" && items.front().status == 33,
            "List must exclude other providers and archived sessions even with IsRead set");
    require(!fake.dispatches, "Reading the catalog must be passive");
}

void delivery() {
    FakeWire fake;
    fake.offerTool = true;
    bool attempted = false;
    bridge::submit(fake, client, session, chat, turn, now, prompt, attempted);
    require(fake.subscriptions == 2 && fake.dispatches == 1 && attempted,
            "Session and default chat must be checked before exactly one dispatch");
    require(fake.incoming.empty(), "Dispatch was not acknowledged");
    require(fake.declinedTool, "Unexpected tool RPC must never be executed");
}

void preflight() {
    {
        FakeWire f; f.sessionState["provider"] = "claude";
        rejectSubmission(f, false, "Provider mismatch");
    }
    {
        FakeWire f; f.sessionState["lifecycle"] = "creating";
        rejectSubmission(f, false, "Session not ready");
    }
    {
        FakeWire f; f.chatState["provider"] = "another-provider";
        rejectSubmission(f, false, "Chat provider mismatch");
    }
    {
        FakeWire f; f.chatState["status"] = 65;
        rejectSubmission(f, false, "Archived chat");
    }
    {
        FakeWire f; f.chatState["turns"].push_back(completed(turn,"already answered"));
        rejectSubmission(f, false, "Duplicate turn");
    }
    {
        FakeWire f; f.chatState["draft"] = message("pending draft");
        rejectSubmission(f, false, "Unsent draft");
    }
    {
        FakeWire f; f.chatState["queuedMessages"] = Json::array({message("pending message")});
        rejectSubmission(f, false, "Queued message");
    }
    {
        FakeWire f; f.wrongSnapshot = true;
        rejectSubmission(f, false, "Snapshot channel mismatch");
    }
    {
        FakeWire f; f.protocol = "999.0.0";
        rejectSubmission(f, false, "Unsupported protocol");
    }
    {
        FakeWire f; f.chatState["activeTurn"] = {{"id","busy"},{"message",message("existing")},
                                                {"responseParts",Json::array()}};
        f.chatState["status"] = 8;
        rejectSubmission(f, false, "Already running");
    }
    {
        FakeWire f; f.chatState["status"] = 24;
        rejectSubmission(f, false, "Input needed");
    }
    for (const auto mode : {"read-only", "hidden"}) {
        FakeWire f;
        f.sessionState["chats"][0]["interactivity"] = mode;
        f.chatState["interactivity"] = mode;
        rejectSubmission(f, false, mode);
    }
    {
        FakeWire f;
        rejectSubmission(f, false, "Default chat changed", other);
    }
    {
        FakeWire f; f.dropInit = true;
        rejectSubmission(f, false, "Timed out before sending");
        require(f.timeouts == 1, "Connection should stop after one timeout");
    }
}

void history() {
    FakeWire f;
    auto main = completed(turn, "첫 줄");
    auto& parts = main["responseParts"];
    for (const auto kind : {"toolCall","reasoning","contentRef","systemNotification","inputRequest","error"})
        parts.push_back({{"id","hidden"},{"kind",kind},{"content","PRIVATE"}});
    parts.push_back({{"kind","markdown"},{"id","last"},{"content","끝 줄"}});
    f.chatState["turns"] = Json::array({completed("earlier","PRIVATE"),main,completed("later","PRIVATE")});
    auto result = bridge::inspectChat(f, client, session, chat, turn);
    require(result.turnState == "complete" && result.uri == chat && result.writable,
            "Did not inspect expected completed turn");
    require(result.reply.find("첫 줄") == 0 && result.reply.find("끝 줄") != string::npos &&
            result.reply.find("PRIVATE") == string::npos, "Only matching answer markdown may be returned");
    require(f.dispatches == 0, "Inspection must be passive");

    FakeWire missing;
    missing.chatState["turns"] = Json::array({completed("unrelated","PRIVATE")});
    auto absent = bridge::inspectChat(missing, client, session, chat, turn);
    require(absent.turnState.empty() && absent.reply.empty(), "Missing turn must not leak another answer");
    for (auto state : {"cancelled","error"}) {
        FakeWire ended;
        auto item = completed(turn,"PRIVATE");
        item["state"] = state;
        ended.chatState["turns"].push_back(item);
        auto r = bridge::inspectChat(ended, client, session, chat, turn);
        require(r.turnState == state && r.reply.empty(), "Wrong terminal state or partial text leaked");
    }
    FakeWire busy;
    busy.chatState["activeTurn"] = {{"id",turn},{"message",message(prompt)},{"responseParts",Json::array()}};
    busy.chatState["status"] = 8;
    auto active = bridge::inspectChat(busy, client, session, chat, turn);
    require(active.turnState == "active" && !active.writable, "Active turn must block a second request");
}

void ambiguous() {
    for (auto fault : {Ack::silent, Ack::failedWrite, Ack::wrongClient, Ack::wrongSeq,
                       Ack::wrongChat, Ack::wrongTurn, Ack::rejected}) {
        FakeWire fake;
        fake.ack = fault;
        rejectSubmission(fake, true, "Lost, mismatched, or ambiguous acknowledgment");
    }
}
} // namespace

int main() {
    try {
        sessionList();
        delivery();
        preflight();
        history();
        ambiguous();
        std::cout << "PASS: session list, one dispatch, preflight, history, ambiguous delivery\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
