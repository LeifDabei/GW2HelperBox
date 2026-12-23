#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "MemoryScanner.h"

namespace GameContext
{
    using Address = MemoryScanner::Address;

    /* Addresses that hold the context of the game, one per thread. */
    [[nodiscard]] std::vector<Address> Slots(const MemoryScanner &scanner);

    /* Compares machine code of a function from the function table of an object, to notice when the game was updated. */
    [[nodiscard]] bool HasCode(const MemoryScanner &scanner, Address object, Address table_offset, Address code_offset, std::span<const std::uint8_t> code);
}
