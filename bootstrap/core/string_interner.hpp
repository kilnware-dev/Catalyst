#pragma once

#include "types.hpp"
#include "identifier.hpp"
#include "arena_allocator.hpp"

#include <string>
#include <unordered_map>
#include <vector>
#include <string_view>

class StringInterner {
  public:
    using Symbol = identifier<std::string, u32>;

    std::string_view find(Symbol id) const;
    Symbol intern(std::string_view str);

    usize size() const noexcept { return strings.size(); }
    bool empty() const noexcept { return strings.empty(); }

  private:
    std::vector<std::string_view> strings;
    std::unordered_map<std::string_view, Symbol> string_to_id;
    ArenaAllocator allocator;
};
