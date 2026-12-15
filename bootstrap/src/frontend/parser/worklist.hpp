#pragma once

#include "frontend/parser/descriptor.hpp"
#include "frontend/parser/flat_set.hpp"

#include <array>
#include <cassert>
#include <deque>
#include <limits>
#include <stdexcept>

namespace frontend {

// Process a token position to saturation before advancing. A terminal moves
// at most two half-token positions; GSS call/return stays at the current
// position or resumes a previously completed rule at that same position.
// Therefore only three position buckets can be live at once.
class worklist {
public:
    explicit worklist(usize start = 0) : current(order(start, 0)) {}

    void reserve(usize count) {
        for (auto& lane : lanes) lane.seen.reserve(count);
    }

    void add(descriptor item, usize token_index, usize byte_offset) {
        const usize target = order(token_index, byte_offset);
        if (target < current || target - current > 2)
            throw std::logic_error("non-monotonic parser descriptor");
        auto& lane = lanes[target % lanes.size()];
        const usize prefix = item.prefix ? item.prefix.index() + 1 : 0;
        if (lane.seen.insert(key{item.production.index(), item.offset, item.stack, item.position, prefix})) {
            lane.pending.push_back(item);
            ++descriptor_count;
            ++pending_count;
        }
    }

    bool empty() const noexcept { return pending_count == 0; }
    usize size() const noexcept { return pending_count; }
    usize descriptors_created() const noexcept { return descriptor_count; }

    descriptor pop() {
        assert(pending_count);
        while (lanes[current % lanes.size()].pending.empty()) {
            // No descriptor can subsequently return to a retired position.
            lanes[current % lanes.size()].seen.clear();
            ++current;
        }
        auto& lane = lanes[current % lanes.size()];
        descriptor item = lane.pending.front();
        lane.pending.pop_front();
        --pending_count;
        return item;
    }

private:
    using key = std::array<usize, 5>;

    struct key_hash {
        usize operator()(const key& value) const noexcept {
            u64 hash = 0xcbf29ce484222325ULL;
            for (usize part : value)
                hash = (hash ^ static_cast<u64>(part)) * 0x100000001b3ULL;
            hash ^= hash >> 33;
            hash *= 0xff51afd7ed558ccdULL;
            hash ^= hash >> 33;
            return static_cast<usize>(hash);
        }
    };

    static usize order(usize token_index, usize byte_offset) {
        if (byte_offset > 1 || token_index > (std::numeric_limits<usize>::max() - byte_offset) / 2)
            throw std::overflow_error("parser position limit exceeded");
        return token_index * 2 + byte_offset;
    }

    struct bucket {
        std::deque<descriptor> pending;
        flat_set<key, key_hash> seen;
    };
    std::array<bucket, 3> lanes;
    usize current{};
    usize descriptor_count{};
    usize pending_count{};
};

} // namespace frontend
