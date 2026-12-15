#pragma once

#include "frontend/parser/descriptor.hpp"
#include "frontend/parser/flat_set.hpp"

#include <array>
#include <deque>

namespace frontend {

class worklist {
public:
    void reserve(usize count) {
        seen.reserve(count);
    }

    void add(descriptor item) {
        const usize prefix = item.prefix ? item.prefix.index() + 1 : 0;
        if (seen.insert(key{item.production.index(), item.offset, item.stack, item.position, prefix})) {
            pending.push_back(item);
            ++descriptor_count;
        }
    }

    bool empty() const noexcept { return pending.empty(); }
    usize size() const noexcept { return pending.size(); }
    usize descriptors_created() const noexcept { return descriptor_count; }

    descriptor pop() {
        descriptor item = pending.front();
        pending.pop_front();
        return item;
    }

private:
    using key = std::array<usize, 5>;

    struct key_hash {
        usize operator()(const key& value) const noexcept {
            usize hash = static_cast<usize>(0x9e3779b97f4a7c15ull);
            for (usize part : value) {
                part ^= part >> 30;
                part *= static_cast<usize>(0xbf58476d1ce4e5b9ull);
                part ^= part >> 27;
                part *= static_cast<usize>(0x94d049bb133111ebull);
                part ^= part >> 31;
                hash ^= part + static_cast<usize>(0x9e3779b97f4a7c15ull) + (hash << 6) + (hash >> 2);
            }
            return hash;
        }
    };

    std::deque<descriptor> pending;
    flat_set<key, key_hash> seen;
    usize descriptor_count{};
};

} // namespace frontend
