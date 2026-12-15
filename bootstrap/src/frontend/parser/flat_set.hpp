#pragma once

#include "core/types.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace frontend {

template <typename Key, typename Hash>
class flat_set {
public:
    void reserve(usize requested) {
        if (requested > std::numeric_limits<usize>::max() - requested / 4 - 1) {
            throw std::length_error("parser set capacity exceeded");
        }

        const usize target = requested + requested / 4 + 1;
        usize capacity = keys.size();
        if (capacity == 0) {
            capacity = 16;
        }
        while (capacity < target) {
            if (capacity > std::numeric_limits<usize>::max() / 2) {
                throw std::length_error("parser set capacity exceeded");
            }
            capacity *= 2;
        }
        if (capacity > keys.size()) {
            rehash(capacity);
        }
    }

    void clear() noexcept {
        std::fill(occupied.begin(), occupied.end(), std::uint8_t{0});
        key_count = 0;
    }

    bool insert(const Key& value) {
        if (keys.empty()) {
            reserve(16);
        } else if (key_count + 1 > keys.size() - keys.size() / 5) {
            if (keys.size() > std::numeric_limits<usize>::max() / 2) {
                throw std::length_error("parser set capacity exceeded");
            }
            rehash(keys.size() * 2);
        }

        usize index = hash(value) & (keys.size() - 1);
        while (occupied[index] != 0) {
            if (keys[index] == value) {
                return false;
            }
            index = (index + 1) & (keys.size() - 1);
        }
        keys[index] = value;
        occupied[index] = 1;
        ++key_count;
        return true;
    }

private:
    std::vector<Key> keys;
    std::vector<std::uint8_t> occupied;
    Hash hash{};
    usize key_count{};

    void rehash(usize capacity) {
        std::vector<Key> previous_keys = std::move(keys);
        std::vector<std::uint8_t> previous_occupied = std::move(occupied);
        keys.resize(capacity);
        occupied.assign(capacity, 0);
        key_count = 0;
        for (usize index = 0; index < previous_keys.size(); ++index) {
            if (previous_occupied[index] != 0) {
                insert_existing(previous_keys[index]);
            }
        }
    }

    void insert_existing(const Key& value) {
        usize index = hash(value) & (keys.size() - 1);
        while (occupied[index] != 0) {
            index = (index + 1) & (keys.size() - 1);
        }
        keys[index] = value;
        occupied[index] = 1;
        ++key_count;
    }
};

} // namespace frontend
