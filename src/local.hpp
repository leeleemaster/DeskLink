#pragma once

#include <memory>
#include <string>
#include <vector>

namespace bridge {

struct LocalHost {
    std::wstring label;
    std::wstring key;
};

// A single consumer owns a connection. One call transfers one UTF-8 message.
// Timeout, protocol error and disconnect are terminal and throw runtime_error.
class Wire {
public:
    virtual ~Wire() = default;
    virtual void write(const std::string& utf8) = 0;
    virtual std::string read(unsigned timeoutMs) = 0;
};

std::vector<LocalHost> editorHosts();
std::unique_ptr<Wire> connectLocal(const LocalHost&);

} // namespace bridge
