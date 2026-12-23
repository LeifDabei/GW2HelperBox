#include "BlockList.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>

#include "GameContext.h"
#include "MemoryScanner.h"

namespace
{
    using Address = MemoryScanner::Address;
    using UserId = std::array<std::uint8_t, 16>;

    /* offsets of the game client from 2026-12-17 */
    constexpr Address CONTEXT_PORTAL = 0x1f8;
    constexpr Address PORTAL_USERS = 0x360;
    constexpr Address PORTAL_CONTACTS = 0x3f0;
    constexpr Address LIST_FIRST = 0x10;
    constexpr Address LINK_NEXT = 0x8;
    constexpr Address CONTACT_USER_ID = 0x20;
    constexpr Address CONTACT_RELATION = 0xc0;
    constexpr Address CONTACT_NICKNAME = 0xc8;
    constexpr Address USER_ID = 0x18;
    constexpr Address USER_NAME = 0x280;

    constexpr std::uint32_t RELATION_BLOCKED = 0;
    constexpr std::size_t MAX_NAME_LENGTH = 0x48;
    constexpr std::size_t MAX_LIST_SIZE = 20000;

    /* machine code of the game that contains the offsets above */
    constexpr std::array<std::uint8_t, 7> ADD_CONTACTS = {0x48, 0x81, 0xc1, 0xf0, 0x03, 0x00, 0x00};
    constexpr std::array<std::uint8_t, 7> ADD_USERS = {0x48, 0x81, 0xc1, 0x60, 0x03, 0x00, 0x00};
    constexpr std::array<std::uint8_t, 5> GET_CONTACT_USER_ID = {0x48, 0x8d, 0x41, 0x20, 0xc3};
    constexpr std::array<std::uint8_t, 8> GET_CONTACT_NICKNAME = {0x48, 0x8d, 0x81, 0xc8, 0x00, 0x00, 0x00, 0xc3};
    constexpr std::array<std::uint8_t, 7> GET_CONTACT_RELATION = {0x8b, 0x81, 0xc0, 0x00, 0x00, 0x00, 0xc3};
    constexpr std::array<std::uint8_t, 5> GET_USER_ID = {0x48, 0x8d, 0x41, 0x18, 0xc3};
    constexpr std::array<std::uint8_t, 8> GET_USER_NAME = {0x48, 0x8d, 0x81, 0x80, 0x02, 0x00, 0x00, 0xc3};

    bool is_portal(const MemoryScanner &scanner, const Address object)
    {
        return GameContext::HasCode(scanner, object, 0xf0, 0, ADD_CONTACTS) && GameContext::HasCode(scanner, object, 0x280, 0x16, ADD_USERS);
    }

    bool is_contact(const MemoryScanner &scanner, const Address object)
    {
        return GameContext::HasCode(scanner, object, 0x30, 0, GET_CONTACT_USER_ID) &&
               GameContext::HasCode(scanner, object, 0x40, 0, GET_CONTACT_NICKNAME) &&
               GameContext::HasCode(scanner, object, 0x48, 0, GET_CONTACT_RELATION);
    }

    bool is_user(const MemoryScanner &scanner, const Address object)
    {
        return GameContext::HasCode(scanner, object, 0x130, 0, GET_USER_ID) && GameContext::HasCode(scanner, object, 0x138, 0, GET_USER_NAME);
    }

    Address find_portal(const MemoryScanner &scanner)
    {
        for (const auto slot : GameContext::Slots(scanner))
        {
            const auto context = scanner.ReadValue<Address>(slot).value_or(0);
            const auto portal = context != 0 ? scanner.ReadValue<Address>(context + CONTEXT_PORTAL).value_or(0) : 0;
            if (portal != 0 && is_portal(scanner, portal))
                return portal;
        }
        return 0;
    }

    std::vector<Address> list_objects(const MemoryScanner &scanner, const Address list)
    {
        std::vector<Address> objects;
        const auto link_offset = scanner.ReadValue<std::int32_t>(list);
        if (!link_offset.has_value())
            return objects;

        /* the lowest bit marks the end of the list */
        auto object = scanner.ReadValue<Address>(list + LIST_FIRST).value_or(0);
        while (object != 0 && (object & 1) == 0 && objects.size() < MAX_LIST_SIZE)
        {
            objects.push_back(object);
            object = scanner.ReadValue<Address>(object + *link_offset + LINK_NEXT).value_or(0);
        }
        return objects;
    }

    std::string read_text(const MemoryScanner &scanner, const Address address)
    {
        std::wstring text;
        while (address != 0 && text.size() < MAX_NAME_LENGTH)
        {
            const auto character = scanner.ReadValue<wchar_t>(address + text.size() * sizeof(wchar_t)).value_or(L'\0');
            if (character == L'\0')
                break;
            text += character;
        }

        const auto length = static_cast<int>(text.size());
        std::string result(static_cast<std::size_t>(WideCharToMultiByte(CP_UTF8, 0, text.data(), length, nullptr, 0, nullptr, nullptr)), '\0');
        WideCharToMultiByte(CP_UTF8, 0, text.data(), length, result.data(), static_cast<int>(result.size()), nullptr, nullptr);
        return result;
    }
}

std::optional<std::vector<BlockList::Player>> BlockList::Read()
{
    const MemoryScanner scanner;
    const auto portal = find_portal(scanner);
    if (portal == 0)
        return std::nullopt;

    const auto contacts = list_objects(scanner, portal + PORTAL_CONTACTS);
    if (!contacts.empty() && !is_contact(scanner, contacts.front()))
        return std::nullopt;

    std::vector<Player> players;
    std::map<UserId, std::size_t> player_indices;
    for (const auto contact : contacts)
    {
        const auto user_id = scanner.ReadValue<UserId>(contact + CONTACT_USER_ID);
        if (!user_id.has_value() || scanner.ReadValue<std::uint32_t>(contact + CONTACT_RELATION) != RELATION_BLOCKED)
            continue;

        player_indices[*user_id] = players.size();
        players.push_back(Player{{}, read_text(scanner, scanner.ReadValue<Address>(contact + CONTACT_NICKNAME).value_or(0))});
    }
    if (players.empty())
        return players;

    const auto users = list_objects(scanner, portal + PORTAL_USERS);
    if (users.empty() || !is_user(scanner, users.front()))
        return std::nullopt;

    for (const auto user : users)
    {
        const auto user_id = scanner.ReadValue<UserId>(user + USER_ID);
        const auto player = user_id.has_value() ? player_indices.find(*user_id) : player_indices.end();
        if (player == player_indices.end())
            continue;

        /* the game stores the account name behind a colon */
        const auto name = read_text(scanner, user + USER_NAME);
        players[player->second].account_name = name.substr(name.find(':') + 1);
    }
    return players;
}
