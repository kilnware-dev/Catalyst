#pragma once
#include "driver/daemon/protocol.hpp"
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>

namespace driver::daemon {
class Connection {
public:
    class Impl;
    explicit Connection(std::unique_ptr<Impl> impl);
    ~Connection();
    Connection(Connection&&) noexcept;
    Connection& operator=(Connection&&) noexcept;
    Message receive(std::chrono::milliseconds timeout);
    void send(const Message& message, std::chrono::milliseconds timeout);
    void confirm(std::chrono::milliseconds timeout);
    void await_confirmation(std::chrono::milliseconds timeout);
    static Connection connect();
private:
    std::unique_ptr<Impl> impl;
};

class Listener {
public:
    Listener();
    ~Listener();
    std::optional<Connection> accept(std::chrono::milliseconds timeout);
    const std::filesystem::path& artifact_directory() const;
private:
    class Impl;
    std::unique_ptr<Impl> impl;
};
}
