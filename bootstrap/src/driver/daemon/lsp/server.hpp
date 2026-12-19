#pragma once
#include <nlohmann/json.hpp>
#include <iostream>
#include <stdexcept>
#include <string>
#include <optional>
#include <filesystem>
#include <mutex>
#include <algorithm>

namespace driver::daemon::lsp {
using Json = nlohmann::json;
inline std::optional<Json> receive() {
    std::string line;
    std::size_t length = 0;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) break;
        if (line.starts_with("Content-Length:")) length = std::stoull(line.substr(15));
    }
    if (!std::cin) return std::nullopt;
    if (!length || length > 16 * 1024 * 1024) throw std::runtime_error("invalid LSP frame length");
    std::string body(length, '\0');
    if (!std::cin.read(body.data(), length)) throw std::runtime_error("truncated LSP frame");
    return Json::parse(body);
}
inline void send(const Json& message) {
    auto body = message.dump(-1, ' ', false, Json::error_handler_t::replace);
    static std::mutex output;
    std::lock_guard lock(output);
    std::cout << "Content-Length: " << body.size() << "\r\n\r\n" << body << std::flush;
}
inline void notify(const std::string& method, Json params) {
    send({{"jsonrpc", "2.0"}, {"method", method}, {"params", std::move(params)}});
}
inline std::string uri_path(std::string uri) {
    if (!uri.starts_with("file://")) throw std::runtime_error("only file URIs are supported");
    uri.erase(0, 7);
    if (!uri.starts_with('/')) throw std::runtime_error("remote file URI is unsupported");
    std::string result;
    for (std::size_t i = 0; i < uri.size(); ++i) {
        if (uri[i] == '%' && i + 2 < uri.size()) {
            result += static_cast<char>(std::stoi(uri.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else result += uri[i];
    }
#ifdef _WIN32
    if (result.size() > 2 && result[2] == ':') result.erase(0, 1);
#endif
    return result;
}
inline std::string file_uri(std::string path) {
#ifdef _WIN32
    for (auto& c : path) if (c == '\\') c = '/';
    path.insert(0, "/");
#endif
    std::string result = "file://";
    constexpr char hex[] = "0123456789ABCDEF";
    for (unsigned char c : path) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/' || c == ':' || c == '-' || c == '_' || c == '.' || c == '~') result += c;
        else { result += '%'; result += hex[c >> 4]; result += hex[c & 15]; }
    }
    return result;
}
// Translate an LSP UTF-16 position to an exact UTF-8 byte boundary.
inline std::size_t byte_offset(std::string_view text, const Json& position) {
    const auto target_line = position.at("line").get<std::size_t>();
    const auto target_column = position.at("character").get<std::size_t>();
    std::size_t line = 0, column = 0, offset = 0;
    while (offset < text.size()) {
        if (line == target_line && column == target_column) return offset;
        const auto c = static_cast<unsigned char>(text[offset]);
        if (c == '\r' || c == '\n') {
            if (line == target_line) break;
            if (c == '\r' && offset + 1 < text.size() && text[offset + 1] == '\n') ++offset;
            ++offset; ++line; column = 0;
            continue;
        }
        const std::size_t bytes = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
        offset = std::min(text.size(), offset + bytes);
        column += bytes == 4 ? 2 : 1;
    }
    if (line == target_line && column == target_column) return offset;
    throw std::runtime_error("invalid document edit position");
}
inline void apply_changes(std::string& text, const Json& changes) {
    for (const auto& change : changes) {
        auto replacement = change.at("text").get<std::string>();
        if (!change.contains("range")) { text = std::move(replacement); continue; }
        const auto& range = change.at("range");
        const auto first = byte_offset(text, range.at("start"));
        const auto last = byte_offset(text, range.at("end"));
        if (last < first) throw std::runtime_error("invalid document edit range");
        text.replace(first, last - first, replacement);
    }
}
inline Json position(std::string_view text, std::size_t offset) {
    std::size_t line = 0, column = 0;
    for (std::size_t i = 0; i < std::min(offset, text.size()); ++i) {
        unsigned char c = text[i];
        if (c == '\n' || (c == '\r' && (i + 1 == text.size() || text[i+1] != '\n'))) { ++line; column = 0; }
        else if (c == '\r') continue;
        else if ((c & 0xc0) != 0x80) column += c >= 0xf0 ? 2 : 1;
    }
    return {{"line", line}, {"character", column}};
}
}
