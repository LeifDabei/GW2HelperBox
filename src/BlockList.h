#pragma once

#include <optional>
#include <string>
#include <vector>

namespace BlockList
{
    struct Player
    {
        std::string account_name;
        std::string nickname;
    };

    /* The players on the block list of the game, only reads its memory. Returns nullopt if the list was not found. */
    [[nodiscard]] std::optional<std::vector<Player>> Read();
}
