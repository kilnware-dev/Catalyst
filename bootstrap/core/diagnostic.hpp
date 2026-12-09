#pragma once

#include "types.hpp"

#include <algorithm>
#include <expected>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace core {

    enum class ErrorCode {
        UnexpectedToken = 1,
        UnexpectedEOF,
        ExpectedToken,
        InvalidIntegerLiteral,
        UnregisteredExpression,
        SemanticError,
        UnsupportedFeature,
    };

    class ErrorCategory final : public std::error_category {
      public:
        const char* name() const noexcept override { return "catalyst"; }
        std::string message(int value) const override {
            switch (static_cast<ErrorCode>(value)) {
            case ErrorCode::UnexpectedToken:
                return "Unexpected token";
            case ErrorCode::UnexpectedEOF:
                return "Unexpected end of input";
            case ErrorCode::ExpectedToken:
                return "Expected token";
            case ErrorCode::InvalidIntegerLiteral:
                return "Invalid integer literal";
            case ErrorCode::UnregisteredExpression:
                return "Unregistered expression";
            case ErrorCode::SemanticError:
                return "Semantic error";
            case ErrorCode::UnsupportedFeature:
                return "Unsupported feature";
            }
            return "Unknown compiler error";
        }
    };

    inline const std::error_category& error_category() noexcept {
        static ErrorCategory category;
        return category;
    }

    inline std::error_code make_error_code(ErrorCode code) noexcept { return {static_cast<int>(code), error_category()}; }

    struct SourceSpan {
        usize offset{};
        usize length{};
    };

    class Error {
      public:
        Error(ErrorCode code, SourceSpan span, std::string message = {})
            : code_(make_error_code(code)), span_(span), message_(std::move(message)) {
            if (!code_) {
                throw std::invalid_argument("Error requires a nonzero error code");
            }
        }
        const std::error_code& code() const noexcept { return code_; }
        SourceSpan span() const noexcept { return span_; }
        const std::string& message() const noexcept { return message_; }

      private:
        std::error_code code_;
        SourceSpan span_;
        std::string message_;
    };

    struct Warning {
        SourceSpan span;
        std::string message;
    };
    struct Diagnostics {
        std::vector<Error> errors;
        std::vector<Warning> warnings;
        bool has_errors() const noexcept { return !errors.empty(); }
        bool has_warnings() const noexcept { return !warnings.empty(); }
        bool ok() const noexcept { return errors.empty(); }
    };

    inline void render_diagnostics(std::string_view source, const Diagnostics& diagnostics, std::ostream& out) {
        auto render = [&](std::string_view label, SourceSpan span, const std::string& message) {
            usize line = 1, column = 1;
            const usize offset = span.offset < source.size() ? span.offset : source.size();
            for (usize i = 0; i < offset; ++i) {
                if (source[i] == '\n') {
                    ++line;
                    column = 1;
                } else {
                    ++column;
                }
            }
            out << label << ": " << (message.empty() ? "diagnostic" : message) << " at " << line << ':' << column << '\n';
            const usize line_start = offset == 0 ? std::string_view::npos : source.rfind('\n', offset - 1);
            const usize begin = line_start == std::string_view::npos ? 0 : line_start + 1;
            const usize line_end = source.find('\n', offset);
            const usize end = line_end == std::string_view::npos ? source.size() : line_end;
            const usize width = span.length == 0 ? 1 : std::min(span.length, end > offset ? end - offset : usize{1});
            out << source.substr(begin, end - begin) << '\n'
                << std::string(column - 1, ' ') << '^' << std::string(width > 1 ? width - 1 : 0, '~') << '\n';
        };
        for (const auto& error : diagnostics.errors) {
            render("error", error.span(), error.message().empty() ? error.code().message() : error.message());
        }
        for (const auto& warning : diagnostics.warnings) {
            render("warning", warning.span, warning.message);
        }
    }

    template <typename T>
    using Result = std::expected<T, Error>;

} // namespace core

namespace std {
    template <>
    struct is_error_code_enum<core::ErrorCode> : true_type {};
} // namespace std
