#pragma once

#include "frontend/parser/descriptor.hpp"

#include <deque>
#include <set>
#include <tuple>

namespace frontend::parser {

class worklist {
public:
    void add(descriptor item) {
        const usize prefix = item.prefix ? item.prefix.index() + 1 : 0;
        if (seen.emplace(item.production.index(), item.offset, item.stack, item.position, prefix).second) {
            pending.push_back(item);
        }
    }

    bool empty() const noexcept { return pending.empty(); }

    descriptor pop() {
        descriptor item = pending.front();
        pending.pop_front();
        return item;
    }

private:
    std::deque<descriptor> pending;
    std::set<std::tuple<usize, usize, usize, usize, usize>> seen;
};

} // namespace frontend::parser
