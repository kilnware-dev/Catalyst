#pragma once

#include "types.hpp"
#include <cstddef>


#include <memory>
#include <vector>

// only use for primitive types without destructors
// unless you want to placement new and manually call destructors
class ArenaAllocator {
  public:
    ArenaAllocator(usize blockSize = 1024 * 1024);

    void* malloc(usize size, usize alignment);

    // free all blocks
    void reset();

  private:
    struct Block {
        std::unique_ptr<u08[]> data;
        usize capacity;
    };
    std::vector<Block> blocks;
    usize current_block;
};
