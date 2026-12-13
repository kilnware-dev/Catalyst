#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace core {
    template <typename Value>
    struct NamedValue {
        std::string_view name;
        Value value;
    };

    template <typename Value, std::size_t Count>
    std::vector<std::string> named_value_names(const std::array<NamedValue<Value>, Count>& choices) {
        std::vector<std::string> names;
        names.reserve(choices.size());
        for (const NamedValue<Value>& choice : choices) {
            names.emplace_back(choice.name);
        }
        return names;
    }

    template <typename Value, std::size_t Count>
    std::optional<Value> find_named_value(const std::array<NamedValue<Value>, Count>& choices, std::string_view name) {
        const auto choice = std::ranges::find_if(choices, [name](const NamedValue<Value>& candidate) { return candidate.name == name; });
        if (choice == choices.end()) {
            return std::nullopt;
        }
        return choice->value;
    }
} // namespace core
