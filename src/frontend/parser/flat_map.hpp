#pragma once
#include "core/types.hpp"
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace frontend {
// Open-addressed index into dense records. Zero denotes an unused bucket.
// Keys retain their full width; no truncation of grammar or token positions.
template<class Key, class Value, class Hash>
class flat_map {
    struct record { Key key; Value value; };
    std::vector<record> records;
    std::vector<u32> buckets;
    Hash hash{};
    void rehash(usize capacity) {
        std::vector<u32> next(capacity);
        for (usize i = 0; i < records.size(); ++i) {
            usize slot = hash(records[i].key) & (capacity - 1);
            while (next[slot]) slot = (slot + 1) & (capacity - 1);
            next[slot] = static_cast<u32>(i + 1);
        }
        buckets.swap(next);
    }
public:
    void clear() noexcept {
        records.clear();
        std::fill(buckets.begin(), buckets.end(), u32{0});
    }
    void reserve(usize count) {
        usize cap = buckets.empty() ? 16 : buckets.size();
        while (count > cap - cap / 4) {
            if (cap > std::numeric_limits<usize>::max()/2)
                throw std::length_error("parser map capacity exceeded");
            cap *= 2;
        }
        if (cap > buckets.size()) rehash(cap);
        records.reserve(count);
    }
    std::pair<Value&, bool> try_emplace(const Key& key, Value value = {}) {
        if (buckets.empty()) rehash(16);
        usize slot = hash(key) & (buckets.size() - 1);
        while (buckets[slot]) {
            auto& current = records[buckets[slot] - 1];
            if (current.key == key) return {current.value, false};
            slot = (slot + 1) & (buckets.size() - 1);
        }
        if (records.size() == std::numeric_limits<u32>::max())
            throw std::length_error("parser map record limit exceeded");
        if (records.size() >= buckets.size() - buckets.size()/4) {
            if (buckets.size() > std::numeric_limits<usize>::max()/2)
                throw std::length_error("parser map capacity exceeded");
            rehash(buckets.size()*2);
            slot = hash(key) & (buckets.size() - 1);
            while (buckets[slot]) slot = (slot+1) & (buckets.size()-1);
        }
        records.push_back({key, value});
        buckets[slot] = static_cast<u32>(records.size());
        return {records.back().value, true};
    }
};
}
