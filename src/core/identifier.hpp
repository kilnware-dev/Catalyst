#pragma once


#include "types.hpp"

template<typename T, typename vnum = u32> 
class identifier {
  public:

    identifier() = default;
    identifier(vnum value);

    explicit operator bool() const;

    usize index() const;

  private:
    vnum value{};
};

