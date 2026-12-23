#include <windows.h>

#include <shellapi.h>
#include <shlwapi.h>
#include <urlmon.h>
#include <wininet.h>

#pragma comment(lib, "wininet.lib")
#pragma comment(lib, "urlmon.lib")
#pragma comment(lib, "shlwapi.lib")

#include <DirectXMath.h>
#include <Windows.h>
#include <d3d11.h>
#include <dxgi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <list>
#include <map>
#include <mutex>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "httpclient/httpclient.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "nlohmann/json.hpp"

#include "API.h"
#include "BlockList.h"
#include "CollectionSkinIDs.h"
#include "Constants.h"
#include "Data.h"
#include "FileDialog.h"
#include "ItemIDs.h"
#include "Render.h"
#include "RenderUI.h"
#include "Settings.h"
#include "Shared.h"
#include "SquadNotes.h"
#include "SquadNotesSync.h"
#include "Types.h"

using json = nlohmann::json;

namespace
{
    constexpr std::array NON_BOSS_RAID_EVENTS = {
        "bandit_trio",
        "spirit_run",
        "escort",
        "river_of_souls",
        "statues_of_grenth",
        "gate",
        "camp",
    };

    struct StrikeEncounterDefinition
    {
        const char *id;
        const char *name;
    };

    constexpr std::array IBS_STRIKE_ENCOUNTERS = {
        StrikeEncounterDefinition{"icebrood_construct", "Shiverpeaks Pass"},
        StrikeEncounterDefinition{"fraenir_of_jormag", "Fraenir of Jormag"},
        StrikeEncounterDefinition{"voice_and_claw", "Voice of the Fallen and Claw of the Fallen"},
        StrikeEncounterDefinition{"whisper_of_jormag", "Whisper of Jormag"},
        StrikeEncounterDefinition{"boneskinner", "Boneskinner"},
        StrikeEncounterDefinition{"cold_war", "Cold War"},
    };

    constexpr std::array EOD_STRIKE_ENCOUNTERS = {
        StrikeEncounterDefinition{"mai_trin", "Aetherblade Hideout"},
        StrikeEncounterDefinition{"ankka", "Xunlai Jade Junkyard"},
        StrikeEncounterDefinition{"minister_li", "Kaineng Overlook"},
        StrikeEncounterDefinition{"the_dragonvoid", "Harvest Temple"},
    };

    constexpr std::array SOTO_STRIKE_ENCOUNTERS = {
        StrikeEncounterDefinition{"dagda", "Cosmic Observatory"},
        StrikeEncounterDefinition{"cerus", "Temple of Febe"},
    };

    constexpr std::array OTHER_STRIKE_ENCOUNTERS = {
        StrikeEncounterDefinition{"old_lions_court", "Old Lion's Court"},
        StrikeEncounterDefinition{"guardians_glade", "Guardian's Glade"},
    };

    constexpr std::array WEEKLY_STRIKE_ACHIEVEMENT_ENCOUNTERS = {
        IBS_STRIKE_ENCOUNTERS[0],
        IBS_STRIKE_ENCOUNTERS[1],
        IBS_STRIKE_ENCOUNTERS[2],
        IBS_STRIKE_ENCOUNTERS[3],
        IBS_STRIKE_ENCOUNTERS[4],
        IBS_STRIKE_ENCOUNTERS[5],
        EOD_STRIKE_ENCOUNTERS[0],
        EOD_STRIKE_ENCOUNTERS[1],
        EOD_STRIKE_ENCOUNTERS[2],
        EOD_STRIKE_ENCOUNTERS[3],
        SOTO_STRIKE_ENCOUNTERS[0],
        SOTO_STRIKE_ENCOUNTERS[1],
        OTHER_STRIKE_ENCOUNTERS[0],
        OTHER_STRIKE_ENCOUNTERS[1],
    };

    bool strike_encounter_id_matches(const std::string &event_id, const StrikeEncounterDefinition &encounter)
    {
        if (event_id == encounter.id)
            return true;
        return std::string(encounter.id) == "the_dragonvoid" && event_id == "dragonvoid";
    }

    template <std::size_t Size>
    bool contains_strike_encounter(const std::array<StrikeEncounterDefinition, Size> &encounters,
                                   const std::string &event_id)
    {
        return std::any_of(encounters.begin(), encounters.end(), [&](const StrikeEncounterDefinition &encounter)
                           { return strike_encounter_id_matches(event_id, encounter); });
    }

    bool is_weekly_strike_encounter(const std::string &event_id)
    {
        return contains_strike_encounter(IBS_STRIKE_ENCOUNTERS, event_id) ||
               contains_strike_encounter(EOD_STRIKE_ENCOUNTERS, event_id) ||
               contains_strike_encounter(SOTO_STRIKE_ENCOUNTERS, event_id) ||
               contains_strike_encounter(OTHER_STRIKE_ENCOUNTERS, event_id) ||
               event_id == "kela" || event_id == "vloxx";
    }

    bool parse_weekly_strike_achievement(const json &response, std::set<std::string> &cleared_events)
    {
        constexpr auto achievement_id = 9125;
        const json *progress = nullptr;

        if (response.is_object() && response.value("id", 0) == achievement_id)
            progress = &response;
        else if (response.is_array())
        {
            const auto entry = std::find_if(response.begin(), response.end(), [](const json &candidate)
                                            { return candidate.value("id", 0) == achievement_id; });
            if (entry != response.end())
                progress = &*entry;
        }

        if (progress == nullptr || !progress->contains("bits") || !(*progress)["bits"].is_array())
            return false;

        cleared_events.clear();
        for (const auto &bit : (*progress)["bits"])
        {
            if (!bit.is_number_unsigned() && !bit.is_number_integer())
                continue;

            const auto index = bit.get<int>();
            if (index >= 0 && index < static_cast<int>(WEEKLY_STRIKE_ACHIEVEMENT_ENCOUNTERS.size()))
                cleared_events.insert(WEEKLY_STRIKE_ACHIEVEMENT_ENCOUNTERS[index].id);
        }
        return true;
    }

    constexpr std::array<const char *, static_cast<std::size_t>(DailyRaidBounty::Count)> DAILY_RAID_BOUNTY_NAMES = {
        "Shiverpeaks Pass",
        "Voice and Claw of the Fallen",
        "Fraenir of Jormag",
        "Gorseval",
        "Cairn",
        "Mursaat Overseer",
        "Aetherblade Hideout",
        "Cardinal Sabir",
        "Whisper of Jormag",
        "Vale Guardian",
        "Cosmic Observatory",
        "Cold War",
        "Boneskinner",
        "Sabetha",
        "Xunlai Jade Junkyard",
        "Temple of Febe",
        "Keep Construct",
        "Kela",
        "Slothasor",
        "Matthias",
        "Xera",
        "Samarog",
        "Conjured Amalgamate",
        "Twin Largos",
        "Decima",
        "Cardinal Adina",
        "Old Lion's Court",
        "Ura",
        "Kaineng Overlook",
        "Deimos",
        "Qadim",
        "Qadim the Peerless",
        "Soulless Horror",
        "Harvest Temple",
        "Dhuum",
        "Greer",
    };

    constexpr std::array BOSS_1_DAILY_ROTATION = {
        DailyRaidBounty::ShiverpeaksPass,
        DailyRaidBounty::VoiceAndClawOfTheFallen,
        DailyRaidBounty::FraenirOfJormag,
        DailyRaidBounty::Gorseval,
        DailyRaidBounty::Cairn,
        DailyRaidBounty::MursaatOverseer,
    };

    constexpr std::array BOSS_2_DAILY_ROTATION = {
        DailyRaidBounty::AetherbladeHideout,
        DailyRaidBounty::CardinalSabir,
        DailyRaidBounty::WhisperOfJormag,
        DailyRaidBounty::ValeGuardian,
        DailyRaidBounty::CosmicObservatory,
        DailyRaidBounty::ColdWar,
        DailyRaidBounty::Boneskinner,
        DailyRaidBounty::Sabetha,
        DailyRaidBounty::XunlaiJadeJunkyard,
        DailyRaidBounty::TempleOfFebe,
        DailyRaidBounty::KeepConstruct,
        DailyRaidBounty::Kela,
    };

    constexpr std::array BOSS_3_DAILY_ROTATION = {
        DailyRaidBounty::Slothasor,
        DailyRaidBounty::Matthias,
        DailyRaidBounty::Xera,
        DailyRaidBounty::Samarog,
        DailyRaidBounty::ConjuredAmalgamate,
        DailyRaidBounty::TwinLargos,
        DailyRaidBounty::Decima,
        DailyRaidBounty::CardinalAdina,
        DailyRaidBounty::OldLionsCourt,
        DailyRaidBounty::Ura,
        DailyRaidBounty::KainengOverlook,
        DailyRaidBounty::Deimos,
    };

    constexpr std::array BOSS_4_DAILY_ROTATION = {
        DailyRaidBounty::Qadim,
        DailyRaidBounty::QadimThePeerless,
        DailyRaidBounty::SoullessHorror,
        DailyRaidBounty::HarvestTemple,
        DailyRaidBounty::Dhuum,
        DailyRaidBounty::Greer,
    };

    constexpr const char *daily_raid_bounty_name(DailyRaidBounty bounty)
    {
        return DAILY_RAID_BOUNTY_NAMES[static_cast<std::size_t>(bounty)];
    }

    std::size_t current_daily_raid_rotation_index()
    {
        constexpr auto anchor_date = std::chrono::sys_days{
            std::chrono::year{2026} / std::chrono::month{9} / std::chrono::day{17}};
        constexpr auto anchor_index = 8LL;
        constexpr auto cycle_length = static_cast<long long>(BOSS_2_DAILY_ROTATION.size());

        const auto today = std::chrono::floor<std::chrono::days>(std::chrono::system_clock::now());
        const auto elapsed_days = (today - anchor_date).count();
        const auto index = (elapsed_days + anchor_index) % cycle_length;
        return static_cast<std::size_t>(index < 0 ? index + cycle_length : index);
    }

    std::array<DailyRaidBounty, 4> current_daily_raid_bounties()
    {
        const auto rotation_index = current_daily_raid_rotation_index();
        return {
            BOSS_1_DAILY_ROTATION[rotation_index % BOSS_1_DAILY_ROTATION.size()],
            BOSS_2_DAILY_ROTATION[rotation_index],
            BOSS_3_DAILY_ROTATION[rotation_index],
            BOSS_4_DAILY_ROTATION[rotation_index % BOSS_4_DAILY_ROTATION.size()],
        };
    }

    std::string normalized_raid_name(std::string value)
    {
        value.erase(std::remove_if(value.begin(), value.end(), [](const unsigned char c)
                                   { return !std::isalnum(c); }),
                    value.end());
        std::transform(value.begin(), value.end(), value.begin(), [](const unsigned char c)
                       { return static_cast<char>(std::tolower(c)); });
        return value;
    }

    bool raid_event_matches_bounty(const std::string &event_id, const DailyRaidBounty bounty)
    {
        if (normalized_raid_name(event_id) == normalized_raid_name(daily_raid_bounty_name(bounty)))
            return true;

        switch (bounty)
        {
        case DailyRaidBounty::ShiverpeaksPass:
            return event_id == "icebrood_construct";
        case DailyRaidBounty::VoiceAndClawOfTheFallen:
            return event_id == "voice_and_claw";
        case DailyRaidBounty::AetherbladeHideout:
            return event_id == "mai_trin";
        case DailyRaidBounty::CosmicObservatory:
            return event_id == "dagda";
        case DailyRaidBounty::XunlaiJadeJunkyard:
            return event_id == "ankka";
        case DailyRaidBounty::TempleOfFebe:
            return event_id == "cerus";
        case DailyRaidBounty::KainengOverlook:
            return event_id == "minister_li";
        case DailyRaidBounty::HarvestTemple:
            return event_id == "the_dragonvoid" || event_id == "dragonvoid";
        case DailyRaidBounty::Kela:
            return event_id == "guardians_glade";
        default:
            return false;
        }
    }

    void render_daily_raid_rotations(const std::set<std::string> &cleared_raid_events,
                                     const std::set<std::string> &cleared_strike_events)
    {
        const auto current_bounties = current_daily_raid_bounties();
        const auto bounty_is_cleared = [&](const DailyRaidBounty bounty)
        {
            const auto matches_bounty = [&](const std::string &event_id)
            { return raid_event_matches_bounty(event_id, bounty); };
            return std::any_of(cleared_raid_events.begin(), cleared_raid_events.end(), matches_bounty) ||
                   std::any_of(cleared_strike_events.begin(), cleared_strike_events.end(), matches_bounty);
        };

        ImGui::Spacing();
        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "Today's Raid Bounties (UTC reset)");
        constexpr ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg;
        if (ImGui::BeginTable("CurrentDailyRaidBountiesTable", 4, flags))
        {
            ImGui::TableSetupColumn("Boss 1", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Boss 2", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Boss 3", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Boss 4", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableHeadersRow();
            ImGui::TableNextRow();
            for (const auto bounty : current_bounties)
            {
                ImGui::TableNextColumn();
                const auto cleared = bounty_is_cleared(bounty);
                if (cleared)
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.4f, 1.0f, 0.4f, 1.0f));
                ImGui::TextWrapped("%s Raid Bounty: %s", cleared ? "[x]" : "[ ]", daily_raid_bounty_name(bounty));
                if (cleared)
                    ImGui::PopStyleColor();
            }
            ImGui::EndTable();
        }

        ImGui::SetNextItemOpen(false, ImGuiCond_Once);
        if (!ImGui::CollapsingHeader("Full Daily Raid Bounty Rotation"))
            return;

        if (!ImGui::BeginTable("DailyRaidBountyRotationTable", 4, flags))
            return;

        ImGui::TableSetupColumn("Boss 1", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Boss 2", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Boss 3", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Boss 4", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();

        const auto render_cell = [&](const auto &rotation, std::size_t row, DailyRaidBounty current)
        {
            ImGui::TableNextColumn();
            if (row < rotation.size())
            {
                const auto selected = rotation[row] == current;
                const auto cleared = selected && bounty_is_cleared(rotation[row]);
                if (selected)
                    ImGui::PushStyleColor(ImGuiCol_Text, cleared ? ImVec4(0.4f, 1.0f, 0.4f, 1.0f)
                                                               : ImVec4(1.0f, 0.85f, 0.4f, 1.0f));
                ImGui::TextWrapped("%zu. %sRaid Bounty: %s", row + 1,
                                   selected ? (cleared ? "[x] " : "[ ] ") : "",
                                   daily_raid_bounty_name(rotation[row]));
                if (selected)
                    ImGui::PopStyleColor();
            }
        };

        for (std::size_t row = 0; row < BOSS_2_DAILY_ROTATION.size(); ++row)
        {
            ImGui::TableNextRow();
            render_cell(BOSS_1_DAILY_ROTATION, row, current_bounties[0]);
            render_cell(BOSS_2_DAILY_ROTATION, row, current_bounties[1]);
            render_cell(BOSS_3_DAILY_ROTATION, row, current_bounties[2]);
            render_cell(BOSS_4_DAILY_ROTATION, row, current_bounties[3]);
        }

        ImGui::EndTable();
    }

    bool copied_name_popup_requested = false;
    auto copied_name_until = std::chrono::steady_clock::now();

    std::string get_url_for_request_id(const std::string &request_id)
    {
        static const std::map<std::string, std::string> url_map = {
            {"rare_gear_salvage", "https://wiki.guildwars2.com/wiki/Piece_of_Rare_Unidentified_Gear/Salvage_Rate"},
            {"gear_salvage", "https://wiki.guildwars2.com/wiki/Piece_of_Unidentified_Gear/Salvage_Rate"},
            {"common_gear_salvage", "https://wiki.guildwars2.com/wiki/Piece_of_Common_Unidentified_Gear/Salvage_Rate"},
            {"lodestone_forge", "https://fast.farming-community.eu/conversions/spirit-shard"},
            {"charm_brilliance_forge", "https://fast.farming-community.eu/conversions/spirit-shard/charm-of-brilliance"},
            {"krait_shield_craft", "https://wiki.guildwars2.com/wiki/Krait_Shell"},
            {"krait_trident_craft", "https://wiki.guildwars2.com/wiki/Krait_Trident"},
            {"krait_focus_craft", "https://wiki.guildwars2.com/wiki/Krait_Star"},
            {"thesis_on_masterful_malice", "https://wiki.guildwars2.com/wiki/Thesis_on_Masterful_Malice"},
            {"symbol_enh_forge", "https://fast.farming-community.eu/conversions/spirit-shard/symbol-of-enhancement"},
            {"scholar_rune", "https://wiki.guildwars2.com/wiki/Superior_Rune_of_the_Scholar"},
            {"guardian_rune", "https://wiki.guildwars2.com/wiki/Superior_Rune_of_the_Guardian"},
            {"dragonhunter_rune", "https://wiki.guildwars2.com/wiki/Superior_Rune_of_the_Dragonhunter"},
            {"relic_of_fireworks", "https://wiki.guildwars2.com/wiki/Relic_of_Fireworks"},
            {"relic_of_thief", "https://wiki.guildwars2.com/wiki/Relic_of_the_Thief"},
            {"relic_of_aristocracy", "https://wiki.guildwars2.com/wiki/Relic_of_the_Aristocracy"},
            {"hard_leather_strap", "https://fast.farming-community.eu/conversions/spirit-shard/charm-of-brilliance"},
            {"sigil_of_impact", "https://wiki.guildwars2.com/wiki/Superior_Sigil_of_Impact"},
            {"sigil_of_doom", "https://wiki.guildwars2.com/wiki/Superior_Sigil_of_Doom"},
            {"sigil_of_torment", "https://wiki.guildwars2.com/wiki/Superior_Sigil_of_Torment"},
            {"sigil_of_bursting", "https://wiki.guildwars2.com/wiki/Superior_Sigil_of_Bursting"},
            {"sigil_of_paralyzation", "https://wiki.guildwars2.com/wiki/Superior_Sigil_of_Paralyzation"}};

        auto it = url_map.find(request_id);
        return (it != url_map.end()) ? it->second : "";
    }

    void open_url_in_browser(const std::string &url)
    {
        if (!url.empty())
        {
            ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    }

    std::string get_clean_category_name(const std::string &input, const bool skip_last_two)
    {
        auto view = input | std::views::transform(
                                [newWord = true](char c) mutable
                                {
                                    if (c == '_')
                                    {
                                        newWord = true;
                                        return ' ';
                                    }
                                    if (newWord)
                                    {
                                        newWord = false;
                                        return static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                                    }
                                    return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                                });

        if (skip_last_two)
            return {view.begin(), view.end() - 2};
        else
            return {view.begin(), view.end()};
    }

    void remove_substring(std::string &str, const std::string &sub)
    {
        size_t pos;
        while ((pos = str.find(sub)) != std::string::npos)
        {
            str.erase(pos, sub.size());
        }
    }

    std::string get_tooltip_for_request(const std::string &request_id, const Data &data)
    {
        const auto it = data.api_string_data.find(request_id);
        if (it == data.api_string_data.end())
            return {};

        const auto it2 = std::find_if(it->second.begin(), it->second.end(), [](const auto &entry)
                                      { return entry.first == "tooltip_str"; });
        return (it2 == it->second.end()) ? std::string{} : it2->second;
    }

    void sort_rows_for_request(std::vector<std::pair<std::string, Price>> &rows, const std::string &request_id)
    {
        const auto to_total_copper = [](const Price &price) -> long long
        {
            return static_cast<long long>(price.gold) * 10000LL + static_cast<long long>(price.silver) * 100LL + price.copper;
        };

        std::stable_sort(rows.begin(), rows.end(), [&](const auto &lhs, const auto &rhs)
                         {
                             const auto lhs_total = to_total_copper(lhs.second);
                             const auto rhs_total = to_total_copper(rhs.second);
                             if (lhs_total == rhs_total)
                                 return lhs.first < rhs.first;

                             return lhs_total < rhs_total; });
    }

    void add_row(const std::string &name, const Price &price, const std::string &tooltip = "")
    {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Text(name.c_str());
        if (ImGui::IsItemHovered() && !tooltip.empty())
        {
            ImGui::BeginTooltip();
            ImGui::TextUnformatted(tooltip.c_str());
            ImGui::EndTooltip();
        }
        ImGui::TableNextColumn();
        ImGui::Text("%d", price.gold);
        ImGui::TableNextColumn();
        ImGui::Text("%d", price.silver);
        ImGui::TableNextColumn();
        ImGui::Text("%d", price.copper);
    }

    Price copper_to_price(int copper)
    {
        const auto negative = copper < 0;
        const auto abs_copper = std::abs(copper);

        auto price = Price{
            .copper = abs_copper % 100,
            .silver = (abs_copper % 10000) / 100,
            .gold = abs_copper / 10000,
        };

        if (negative)
        {
            price.gold = -price.gold;
            price.silver = -price.silver;
            price.copper = -price.copper;
        }

        return price;
    }

    std::string collection_price_to_string(int copper)
    {
        const auto price = copper_to_price(copper);
        auto value = std::to_string(price.gold) + "g";

        if (Settings::ShowCollectionPriceSilver)
            value += " " + std::to_string(price.silver) + "s";
        if (Settings::ShowCollectionPriceCopper)
            value += " " + std::to_string(price.copper) + "c";

        return value;
    }

    std::string coins_str(const long long copper)
    {
        return collection_price_to_string(static_cast<int>(std::abs(copper)));
    }

    std::string signed_coins_str(const long long copper)
    {
        return (copper < 0 ? "-" : "+") + std::to_string(std::abs(copper) / 10000) + "g";
    }

    void add_needed_row(LockedCollection &collection, NeededRow row)
    {
        collection.total_buy_order += row.buy_order;
        collection.total_instant_buy += row.instant_buy;
        collection.has_any_price = collection.total_instant_buy > 0 || collection.total_buy_order > 0;
        collection.rows.push_back(std::move(row));
    }

    /* the mini collections of the game, all other achievements with minis are quests or events */
    constexpr auto MINI_COLLECTIONS_URL = L"https://api.guildwars2.com/v2/achievements?lang=en&ids=1707,1708,1709,3914,4065,4161,4340,4656,"
                                          L"4811,6028,6571,8048,8437,8745,8836,9479";

    std::map<int, std::string> parse_mini_collections(const std::string &response)
    {
        std::map<int, std::string> collection_names;
        try
        {
            for (const auto &collection : json::parse(response))
            {
                auto name = collection.value("name", std::string{});
                /* the font has no em dash */
                if (const auto dash = name.find("\xE2\x80\x94"); dash != std::string::npos)
                    name.replace(dash, 3, ": ");

                for (const auto &bit : collection.value("bits", json::array()))
                {
                    if (bit.value("type", std::string{}) == "Minipet")
                        collection_names[bit.value("id", 0)] = name;
                }
            }
        }
        catch (const std::exception &)
        {
            /* the minis are listed without their collections then */
        }
        return collection_names;
    }

    const auto FRIEND_NOTE_COLOR = ImVec4(0.6f, 0.85f, 0.7f, 1.0f);
    const auto WEAPONS_SECTION_COLOR = ImVec4(0.55f, 0.36f, 0.10f, 1.0f);
    const auto MINIS_SECTION_COLOR = ImVec4(0.12f, 0.42f, 0.42f, 1.0f);

    void render_friend_notes(const std::vector<FriendNote> &friend_notes)
    {
        for (const auto &[friend_name, entry] : friend_notes)
        {
            auto heading = std::format("{} (seen {}x", friend_name, entry.times_seen);
            if (!entry.last_seen.empty())
                heading += ", last " + entry.last_seen;
            ImGui::Spacing();
            ImGui::TextColored(FRIEND_NOTE_COLOR, "%s)", heading.c_str());
            if (!entry.note.empty())
                ImGui::TextUnformatted(entry.note.c_str());
        }
    }

    bool render_section_header(const std::string &label, const ImVec4 &color, const ImGuiTreeNodeFlags flags = 0)
    {
        const auto hovered_color = ImVec4(color.x + 0.08f, color.y + 0.08f, color.z + 0.08f, color.w);
        ImGui::PushStyleColor(ImGuiCol_Header, color);
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, hovered_color);
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, hovered_color);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, 6.0f));
        const auto open = ImGui::CollapsingHeader(label.c_str(), flags);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(3);
        return open;
    }

    void render_friend_name(const FriendNote &friend_note)
    {
        ImGui::TextColored(FRIEND_NOTE_COLOR, "%s", friend_note.friend_name.c_str());
        if (ImGui::IsItemHovered() && !friend_note.entry.last_seen.empty())
            ImGui::SetTooltip("Last seen: %s\nLast character: %s", friend_note.entry.last_seen.c_str(), friend_note.entry.last_character.c_str());
    }

    /* The rows of all people who know the same account share one background. */
    void next_note_row(const int account_index)
    {
        ImGui::TableNextRow();
        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ImGui::GetColorU32(account_index % 2 == 0 ? ImGuiCol_TableRowBg : ImGuiCol_TableRowBgAlt));
    }

    using AccountKeys = std::vector<std::pair<std::string, std::string>>; // name and API key

    /* The buttons to refresh the selected account or all of them. The accounts are requested one after another. */
    void queue_account_refresh(const AccountKeys &accounts, const int selected_index, const bool requested,
                               AccountKeys &queue, std::set<std::string> &failed_accounts)
    {
        const auto refresh = ImGui::Button("Refresh");
        auto refresh_all = false;
        if (accounts.size() > 1)
        {
            ImGui::SameLine();
            refresh_all = ImGui::Button("Refresh All Accounts");
        }
        if ((!refresh && !refresh_all) || requested || !queue.empty())
            return;

        failed_accounts.clear();
        queue = refresh_all ? accounts : AccountKeys{accounts[selected_index]};
        std::erase_if(queue, [](const auto &account)
                      { return account.second.empty(); });
    }

    void render_refresh_progress(const AccountKeys &queue)
    {
        if (queue.empty())
            ImGui::TextUnformatted("Loading...");
        else
            ImGui::Text("Loading... (%zu more accounts)", queue.size());
    }

    void render_failed_accounts(const std::set<std::string> &failed_accounts)
    {
        if (failed_accounts.empty())
            return;

        std::string names;
        for (const auto &name : failed_accounts)
            names += (names.empty() ? "" : ", ") + name;
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "Could not be fully refreshed: %s", names.c_str());
    }

    /* The API does not mark infinite tools, but they are the only rare ones without a level requirement, except for the
       Black Lion tools with limited charges. */
    bool is_infinite_gathering_tool(const json &item)
    {
        constexpr std::array BLACK_LION_TOOLS = {20324, 20325, 20326};
        return item.value("type", std::string{}) == "Gathering" && item.value("rarity", std::string{}) == "Rare" &&
               item.value("level", 0) == 0 &&
               std::ranges::find(BLACK_LION_TOOLS, item.value("id", 0)) == BLACK_LION_TOOLS.end();
    }

    /* Ends the table and keeps its column names visible while the window around it scrolls past them. */
    void end_table_with_pinned_header()
    {
        const auto *table = ImGui::GetCurrentContext()->CurrentTable;
        ImGui::EndTable();

        const auto &visible = ImGui::GetCurrentWindow()->InnerClipRect;
        const auto padding = ImGui::GetStyle().CellPadding.y;
        const auto bottom = visible.Min.y + ImGui::GetTextLineHeight() + padding * 2.0f;
        if (table->OuterRect.Min.y >= visible.Min.y || table->OuterRect.Max.y <= bottom)
            return;

        const auto header_min = ImVec2(table->OuterRect.Min.x, visible.Min.y);
        const auto header_max = ImVec2(table->OuterRect.Max.x, bottom);
        auto background = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
        background.w = 1.0f;
        auto *draw_list = table->InnerWindow->DrawList;
        draw_list->PushClipRect(header_min, header_max);
        draw_list->AddRectFilled(header_min, header_max, ImGui::GetColorU32(background));
        draw_list->AddRectFilled(header_min, header_max, ImGui::GetColorU32(ImGuiCol_TableHeaderBg));
        for (auto column = 0; column < table->ColumnsCount; ++column)
            draw_list->AddText(ImVec2(table->Columns[column].WorkMinX, visible.Min.y + padding), ImGui::GetColorU32(ImGuiCol_Text),
                               ImGui::TableGetColumnName(table, column));
        draw_list->PopClipRect();
    }

    std::string own_account_name()
    {
        const auto *rtapi = Globals::RTAPIData;
        if (rtapi == nullptr || rtapi->GameBuild == 0)
            return {};

        return std::string(rtapi->AccountName, strnlen_s(rtapi->AccountName, sizeof(rtapi->AccountName)));
    }

    std::string own_squad_notes_name()
    {
        return Settings::SquadNotesName.empty() ? own_account_name() : Settings::SquadNotesName;
    }

    void ensure_squad_notes_id()
    {
        if (!Settings::SquadNotesId.empty())
            return;

        Settings::SquadNotesId = SquadNotes::CreateId();
        Settings::Save(Globals::SettingsPath);
    }

    bool is_ready(const std::future<std::string> &future)
    {
        return future.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }

    std::optional<int> get_api_int_value(const OrderedIntValues &values, const std::string &key)
    {
        const auto value = std::find_if(values.begin(), values.end(), [&](const auto &entry)
                                        { return entry.first == key; });
        return value == values.end() ? std::nullopt : std::optional<int>{value->second};
    }

    bool render_price_threshold_input(const char *label, const char *id, int &total_copper)
    {
        auto price = copper_to_price(total_copper);
        ImGui::TextUnformatted(label);
        ImGui::SameLine();
        ImGui::PushID(id);

        auto changed = false;
        ImGui::SetNextItemWidth(58.0f);
        changed |= ImGui::InputInt("##Gold", &price.gold, 0, 0, ImGuiInputTextFlags_CharsDecimal);
        ImGui::SameLine();
        ImGui::TextUnformatted("g");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(42.0f);
        changed |= ImGui::InputInt("##Silver", &price.silver, 0, 0, ImGuiInputTextFlags_CharsDecimal);
        ImGui::SameLine();
        ImGui::TextUnformatted("s");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(42.0f);
        changed |= ImGui::InputInt("##Copper", &price.copper, 0, 0, ImGuiInputTextFlags_CharsDecimal);
        ImGui::SameLine();
        ImGui::TextUnformatted("c");

        if (changed)
        {
            price.gold = std::clamp(price.gold, 0, 200000);
            price.silver = std::clamp(price.silver, 0, 99);
            price.copper = std::clamp(price.copper, 0, 99);
            total_copper = price.gold * 10000 + price.silver * 100 + price.copper;
        }

        ImGui::PopID();
        return changed;
    }

    void render_my_orders_table(const char *table_id, const std::vector<MyOrderEntry> &orders, const bool show_difference)
    {
        const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg;
        if (!ImGui::BeginTable(table_id, show_difference ? 5 : 4, flags))
            return;

        ImGui::TableSetupColumn("Item", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Qty", ImGuiTableColumnFlags_WidthFixed, 50.0f);
        ImGui::TableSetupColumn("My Price", ImGuiTableColumnFlags_WidthFixed, 110.0f);
        ImGui::TableSetupColumn("Curr Price", ImGuiTableColumnFlags_WidthFixed, 110.0f);
        if (show_difference)
            ImGui::TableSetupColumn("Diff", ImGuiTableColumnFlags_WidthFixed, 110.0f);
        ImGui::TableHeadersRow();

        if (orders.empty())
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted("No outdated orders found.");
        }

        for (const auto &order : orders)
        {
            const auto my_price = copper_to_price(order.my_price);
            const auto curr_price = copper_to_price(order.curr_price);

            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(order.item_name.c_str());
            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            {
                ImGui::SetClipboardText(order.item_name.c_str());
                copied_name_until = std::chrono::steady_clock::now() + std::chrono::seconds(1);
                copied_name_popup_requested = true;
            }
            ImGui::TableNextColumn();
            ImGui::Text("%d", order.quantity);
            ImGui::TableNextColumn();
            ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "%dg %ds %dc", my_price.gold, my_price.silver, my_price.copper);
            ImGui::TableNextColumn();
            ImGui::Text("%dg %ds %dc", curr_price.gold, curr_price.silver, curr_price.copper);
            if (show_difference)
            {
                const auto difference = copper_to_price(std::abs(order.curr_price - order.my_price));
                ImGui::TableNextColumn();
                ImGui::Text("%dg %ds %dc", difference.gold, difference.silver, difference.copper);
            }
        }

        ImGui::EndTable();
    }

    bool is_tracked_crafting_material(int item_id)
    {
        static const std::set<int> other_materials = {
            ItemIDs::ELDER_WOOD_LOG, ItemIDs::ELDER_WOOD_PLANK,
            ItemIDs::MITHRIL_ORE, ItemIDs::MITHRIL_INGOT};

        static const std::set<int> t5_materials = {
            ItemIDs::LARGE_CLAW, ItemIDs::POTENT_BLOOD, ItemIDs::LARGE_BONE, ItemIDs::INTRICATE_TOTEM,
            ItemIDs::LARGE_FANG, ItemIDs::POTENT_VENOM_SAC, ItemIDs::LARGE_SCALE};

        static const std::set<int> t6_materials = {
            ItemIDs::THICK_LEATHER, ItemIDs::GOSSAMER_SCRAP, ItemIDs::GOSSAMER_THREAD, ItemIDs::SILK_SCRAP,
            ItemIDs::HARDENED_LEATHER, ItemIDs::COARSE_LEATHER, ItemIDs::RUGGED_LEATHER, ItemIDs::ANCIENT_WOOD_LOG,
            ItemIDs::CURED_HARDENED_LEATHER_SQUARE, ItemIDs::ORICHALCUM_ORE, ItemIDs::ECTOPLASM,
            ItemIDs::ELABORATE_TOTEM, ItemIDs::CRYSTALLINE_DUST};

        return other_materials.count(item_id) > 0 || t5_materials.count(item_id) > 0 || t6_materials.count(item_id) > 0;
    }

    void render_my_orders_material_totals_table(const std::vector<MyOrderEntry> &buys, const std::vector<MyOrderEntry> &sells)
    {
        std::map<std::string, int> totals;

        const auto accumulate = [&](const std::vector<MyOrderEntry> &orders)
        {
            for (const auto &order : orders)
                if (is_tracked_crafting_material(order.item_id))
                    totals[order.item_name] += order.quantity;
        };

        accumulate(buys);
        accumulate(sells);

        const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg;
        if (!ImGui::BeginTable("MyOrdersMaterialTotalsTable", 3, flags))
            return;

        ImGui::TableSetupColumn("Material", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Total Ordered", ImGuiTableColumnFlags_WidthFixed, 110.0f);
        ImGui::TableSetupColumn("Stacks", ImGuiTableColumnFlags_WidthFixed, 70.0f);
        ImGui::TableHeadersRow();

        if (totals.empty())
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted("No tracked materials in outdated orders.");
        }

        for (const auto &[name, qty] : totals)
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(name.c_str());
            ImGui::TableNextColumn();
            ImGui::Text("%d", qty);
            ImGui::TableNextColumn();
            ImGui::Text("%.2f", qty / 250.0);
        }

        ImGui::EndTable();
    }

    template <size_t N>
    void _get_ordered_row_data(const std::array<const char *, N> &keys,
                               const std::vector<std::pair<std::string, Price>> &rows,
                               const std::string &tooltip = "")
    {
        for (const auto &row : rows)
        {
            const auto name = get_clean_category_name(row.first, false);
            const auto price = row.second;

            add_row(name, price, tooltip);
        }
    }

    std::vector<std::pair<std::string, Price>> build_rows_for_rendering(const OrderedIntValues &kv)
    {
        auto rows = std::vector<std::pair<std::string, Price>>{};

        if (kv.size() < 3)
            return rows;

        for (size_t i = 0; i + 2 < kv.size();)
        {
            if (kv[i].first.find("_g") == std::string::npos && kv[i].first.find("_s") == std::string::npos && kv[i].first.find("_c") == std::string::npos)
            {
                ++i;
                continue;
            }

            if (i + 2 >= kv.size())
                break;

            const auto &name0 = kv[i].first;
            const auto &name1 = kv[i + 1].first;
            const auto &name2 = kv[i + 2].first;

            const auto val0 = kv[i].second;
            const auto val1 = kv[i + 1].second;
            const auto val2 = kv[i + 2].second;

            const auto gold = name0.ends_with("_g") ? val0 : name1.ends_with("_g") ? val1
                                                                                   : val2;
            const auto silver = name0.ends_with("_s") ? val0 : name1.ends_with("_s") ? val1
                                                                                     : val2;
            const auto copper = name0.ends_with("_c") ? val0 : name1.ends_with("_c") ? val1
                                                                                     : val2;

            const auto transformed_name = std::string{name0.substr(0, name0.size() - 2)};

            const auto price = Price{
                .copper = copper,
                .silver = silver,
                .gold = gold,
            };

            rows.emplace_back(transformed_name, price);
            i += 3;
        }

        return rows;
    }

    void render_rows_for_request(std::vector<std::pair<std::string, Price>> &rows,
                                 const std::string &request_id,
                                 const Data &data)
    {
        const auto tooltip = get_tooltip_for_request(request_id, data);

        if (request_id == "thesis_on_masterful_malice")
            _get_ordered_row_data(API::THESIS_MASTERFUL_MALICE, rows, tooltip);
        // runes
        else if (request_id == "scholar_rune")
            _get_ordered_row_data(API::SCHOLAR_RUNE_NAMES, rows, tooltip);
        else if (request_id == "dragonhunter_rune")
            _get_ordered_row_data(API::DRAGONHUNTER_RUNE_NAMES, rows, tooltip);
        else if (request_id == "guardian_rune")
            _get_ordered_row_data(API::GUARDIAN_RUNE_NAMES, rows, tooltip);
        // relics
        else if (request_id == "relic_of_fireworks")
            _get_ordered_row_data(API::FIREWORKS_NAMES, rows, tooltip);
        else if (request_id == "relic_of_thief")
            _get_ordered_row_data(API::THIEF_NAMES, rows, tooltip);
        else if (request_id == "relic_of_aristocracy")
            _get_ordered_row_data(API::ARISTOCRACY_NAMES, rows, tooltip);
        // sigil
        else if (request_id == "sigil_of_impact")
            _get_ordered_row_data(API::SIGIL_OF_IMPACT_NAMES, rows, tooltip);
        else if (request_id == "sigil_of_torment")
            _get_ordered_row_data(API::SIGIL_OF_TORMENT_NAMES, rows, tooltip);
        else if (request_id == "sigil_of_doom")
            _get_ordered_row_data(API::SIGIL_OF_DOOM_NAMES, rows, tooltip);
        else if (request_id == "sigil_of_bursting")
            _get_ordered_row_data(API::SIGIL_OF_BURSTING_NAMES, rows, tooltip);
        else if (request_id == "sigil_of_paralyzation")
            _get_ordered_row_data(API::SIGIL_OF_PARALYZATION_NAMES, rows, tooltip);
        // gear
        else if (request_id == "krait_shield_craft")
            _get_ordered_row_data(API::KRAIT_SHIELD_CRAFT_NAMES, rows, tooltip);
        else if (request_id == "krait_trident_craft")
            _get_ordered_row_data(API::KRAIT_TRIDENT_CRAFT_NAMES, rows, tooltip);
        else if (request_id == "krait_focus_craft")
            _get_ordered_row_data(API::KRAIT_FOCUS_CRAFT_NAMES, rows, tooltip);
        else if (request_id == "rare_gear_salvage")
            _get_ordered_row_data(API::RARE_GEAR_NAMES, rows, tooltip);
        // gear
        else if (request_id == "gear_salvage")
            _get_ordered_row_data(API::GEAR_SALVAGE_NAMES, rows, tooltip);
        else if (request_id == "common_gear_salvage")
            _get_ordered_row_data(API::COMMON_GEAR_NAMES, rows, tooltip);
        // t5
        else if (request_id == "t5_mats_buy")
        {
            sort_rows_for_request(rows, request_id);
            _get_ordered_row_data(API::T5_MATS_BUY_NAMES, rows, tooltip);
        }
        else if (request_id == "mats_crafting_compare")
        {
            sort_rows_for_request(rows, request_id);
            _get_ordered_row_data(API::MATS_CRAFTING_COMPARE_NAMES, rows, tooltip);
        }
        // forge
        else if (request_id == "symbol_enh_forge")
            _get_ordered_row_data(API::FORGE_ENH_NAMES, rows, tooltip);
        else if (request_id == "charm_brilliance_forge")
            _get_ordered_row_data(API::FORGE_CHARM_NAMES, rows, tooltip);
        else if (request_id == "lodestone_forge")
            _get_ordered_row_data(API::LODESTONE_NAMES, rows, tooltip);
        else if (request_id == "ecto" || request_id == "rare_gear")
        {
            for (const auto &[name, price] : rows)
                add_row(name, price);
        }
    }

    void get_row_data(const OrderedIntValues &kv, const std::string &request_id, const Data &data)
    {
        auto rows = build_rows_for_rendering(kv);
        render_rows_for_request(rows, request_id, data);
    }

}

int Render::render_table(const std::string &request_id)
{
    const auto &kv = data.api_data[request_id];
    if (API::COMMANDS.find(request_id) == API::COMMANDS.end() || data.api_data.find(request_id) == data.api_data.end() || data.api_data[request_id].empty())
    {
        ImGui::Text("No data yet for %s", request_id.c_str());

        return -1;
    }

    ImGuiTableFlags flags = ImGuiTableFlags_Borders;
    if (ImGui::BeginTable(("Prices##" + request_id).c_str(), 4, flags))
    {
        const std::string url = get_url_for_request_id(request_id);
        RenderUI::render_table_header(request_id, url);

        if (API::COMMANDS.find(request_id) != API::COMMANDS.end())
            get_row_data(kv, request_id, data);

        ImGui::EndTable();
    }

    return static_cast<int>(ImGui::GetCursorPosY());
}

int Render::render_custom_item_table(const std::string &request_id, const std::string &display_name)
{
    const auto it = data.api_data.find(request_id);
    if (it == data.api_data.end() || it->second.empty())
    {
        ImGui::Text("No data yet for item %s", display_name.c_str());

        return -1;
    }

    ImGuiTableFlags flags = ImGuiTableFlags_Borders;
    if (ImGui::BeginTable(("Prices##" + request_id).c_str(), 4, flags))
    {
        RenderUI::render_table_header(display_name, "", true);

        const auto rows = build_rows_for_rendering(it->second);
        for (const auto &[name, price] : rows)
            add_row(name, price);

        ImGui::EndTable();
    }

    return static_cast<int>(ImGui::GetCursorPosY());
}

void Render::top_section_child()
{
    if (!show_window)
        return;

    static auto last_refresh_time = std::chrono::steady_clock::now();
    static bool server_started = false;

    if (!server_started)
    {
        const auto server_exe_path = (Globals::AddonPath / "GW2TP_Python.exe").string();
        if (std::filesystem::exists(server_exe_path))
        {
            RenderUI::start_executable(server_exe_path, "server.exe", false);
            Globals::GW2TPServerProcessActive = true;
            (void)Globals::APIDefs->Log(ELogLevel_INFO, Globals::ADDON_NAME, "Auto-started localhost server on first render");
            server_started = true;
        }
    }

    const auto window_width = ImGui::GetWindowContentRegionWidth();
    ImGui::BeginChild("TopSection", ImVec2(window_width, 64.0f), false, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    RenderUI::render_top_controls(data, last_refresh_time);
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::EndChild();
}

void Render::render_tables_for_commands(const std::set<std::string> &commands, uint32_t &idx)
{
    const auto window_width = ImGui::GetWindowContentRegionWidth();
    const auto large_window = window_width > 450.0F;
    const auto very_large_window = window_width > 750.0F;
    const auto child_size = ImVec2(window_width * (very_large_window ? 0.33f : (large_window ? 0.5f : 1.0F)), TABLE_HEIGHT_PX);

    for (const auto command : commands)
    {
        const auto category_it = API::COMMAND_CATEGORY.find(command);
        const auto category = category_it != API::COMMAND_CATEGORY.end() ? category_it->second : API::PriceCategory::Other;
        const auto matches_filter = price_filter == PriceFilter::All ||
                                    (price_filter == PriceFilter::Gear && category == API::PriceCategory::Gear) ||
                                    (price_filter == PriceFilter::Craft && category == API::PriceCategory::Craft) ||
                                    (price_filter == PriceFilter::Runes && category == API::PriceCategory::Rune) ||
                                    (price_filter == PriceFilter::Forges && category == API::PriceCategory::Forge) ||
                                    (price_filter == PriceFilter::Sigils && category == API::PriceCategory::Sigil) ||
                                    (price_filter == PriceFilter::Relics && category == API::PriceCategory::Relic);
        if (!matches_filter)
            continue;

        ImGui::BeginChild(("tableChild" + std::to_string(idx)).c_str(), child_size, false, ImGuiWindowFlags_AlwaysAutoResize);
        const auto table_height = render_table(command);
        ImGui::EndChild();
        if (very_large_window && (idx % 3 != 2))
            ImGui::SameLine();
        else if (!very_large_window && large_window && (idx % 2 == 0))
            ImGui::SameLine();
        ++idx;
    }
}

void Render::table_child()
{
    const auto window_width = ImGui::GetWindowContentRegionWidth();

    constexpr auto filter_width = 160.0f;
    const char *filter_labels[] = {"All", "Gear", "Craft", "Runes", "Forges", "Sigils", "Relics"};
    auto filter_index = static_cast<int>(price_filter);
    ImGui::SetCursorPosX(max(0.0f, (window_width - filter_width) * 0.5f));
    ImGui::SetNextItemWidth(filter_width);
    if (ImGui::Combo("##PriceFilter", &filter_index, filter_labels, IM_ARRAYSIZE(filter_labels)))
        price_filter = static_cast<PriceFilter>(filter_index);

    ImGui::Spacing();

    ImGui::BeginChild("ScrollableContent", ImVec2(window_width, -1.0), false, ImGuiWindowFlags_AlwaysAutoResize);

    auto idx = 0U;
    render_tables_for_commands(API::CRAFT_COMMANDS, idx);
    render_tables_for_commands(API::GEAR_COMMANDS, idx);
    render_tables_for_commands(API::FORGE_COMMANDS, idx);
    render_tables_for_commands(API::RUNE_COMMANDS, idx);
    render_tables_for_commands(API::SIGIL_COMMANDS, idx);
    render_tables_for_commands(API::RELIC_COMMANDS, idx);

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "Watchlist");
    watchlist_child();

    ImGui::EndChild();
}

void Render::my_orders_child()
{
    if (!data.loaded)
    {
        ImGui::TextUnformatted("Loading price data before requesting orders...");
        return;
    }

    if (!data.my_orders_requested)
        data.request_my_orders();
    data.store_my_orders();

    if (ImGui::Button("Refresh My Orders"))
    {
        data.my_orders_requested = false;
        data.request_my_orders();
    }

    ImGui::SameLine();
    if (!data.my_orders_loaded)
        ImGui::TextUnformatted("Loading...");
    else if (!data.my_orders_error.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.0f, 0.0f, 1.0f), "%s", data.my_orders_error.c_str());

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::SetNextItemOpen(true, ImGuiCond_Once);
    if (ImGui::CollapsingHeader(("Buy Orders (Not Highest Bid) (" + std::to_string(data.my_orders_buys.size()) + ")###MyOrdersBuysHeader").c_str()))
        render_my_orders_table("MyOrdersBuysTable", data.my_orders_buys, true);

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::SetNextItemOpen(true, ImGuiCond_Once);
    if (ImGui::CollapsingHeader(("Sell Orders (Not Lowest Sell) (" + std::to_string(data.my_orders_sells.size()) + ")###MyOrdersSellsHeader").c_str()))
        render_my_orders_table("MyOrdersSellsTable", data.my_orders_sells, true);

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::SetNextItemOpen(false, ImGuiCond_Once);
    if (ImGui::CollapsingHeader(("Buy Orders (Highest Bid) (" + std::to_string(data.my_orders_buys_current.size()) + ")###MyOrdersBuysCurrentHeader").c_str()))
        render_my_orders_table("MyOrdersBuysCurrentTable", data.my_orders_buys_current, false);

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::SetNextItemOpen(false, ImGuiCond_Once);
    if (ImGui::CollapsingHeader(("Sell Orders (Lowest Sell) (" + std::to_string(data.my_orders_sells_current.size()) + ")###MyOrdersSellsCurrentHeader").c_str()))
        render_my_orders_table("MyOrdersSellsCurrentTable", data.my_orders_sells_current, false);

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::SetNextItemOpen(false, ImGuiCond_Once);
    if (ImGui::CollapsingHeader("Tracked Material Totals (Elder Wood, Mithril, T5 & T6 Mats)###MyOrdersMaterialTotalsHeader"))
        render_my_orders_material_totals_table(data.my_orders_buys, data.my_orders_sells);

    if (copied_name_popup_requested)
    {
        ImGui::OpenPopup("NameCopiedPopup");
        copied_name_popup_requested = false;
    }

    if (ImGui::BeginPopup("NameCopiedPopup", ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::TextUnformatted("Name copied");
        if (std::chrono::steady_clock::now() >= copied_name_until)
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

void Render::weekly_child()
{
    /* main account first, then any secondary keys the user added in Settings */
    std::vector<std::pair<std::string, std::string>> accounts;
    accounts.emplace_back("Main", Settings::APIKey);
    for (const auto &account : Settings::SecondaryAPIKeys)
        accounts.emplace_back(account.name, account.api_key);

    const auto raid_event_counts = [](const RaidEvent &event)
    { return (!Settings::RaidBossesOnly || event.is_boss) && !is_weekly_strike_encounter(event.id); };
    const auto raid_wing_has_counted_events = [&](const RaidWing &wing)
    { return std::any_of(wing.events.begin(), wing.events.end(), raid_event_counts); };
    const auto raid_wing_complete = [&](const RaidWing &wing)
    {
        const auto relevant_event = std::find_if(wing.events.begin(), wing.events.end(), raid_event_counts);
        return relevant_event != wing.events.end() &&
               std::all_of(wing.events.begin(), wing.events.end(), [&](const RaidEvent &event)
                           { return !raid_event_counts(event) || cleared_raid_events.count(event.id) > 0; });
    };

    if (completions_account_index >= static_cast<int>(accounts.size()))
        completions_account_index = 0;

    ImGui::TextUnformatted("Account");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(200.0f);
    const auto all_raid_wings_complete = weekly_loaded && weekly_error.empty() &&
                                         std::any_of(raid_wings.begin(), raid_wings.end(), raid_wing_has_counted_events) &&
                                         std::all_of(raid_wings.begin(), raid_wings.end(), [&](const RaidWing &wing)
                                                     { return !raid_wing_has_counted_events(wing) || raid_wing_complete(wing); });
    if (all_raid_wings_complete)
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.4f, 1.0f, 0.4f, 1.0f));
    const auto account_combo_open = ImGui::BeginCombo("##CompletionsAccount", accounts[completions_account_index].first.c_str());
    if (all_raid_wings_complete)
        ImGui::PopStyleColor();
    if (account_combo_open)
    {
        for (auto account_index = 0; account_index < static_cast<int>(accounts.size()); ++account_index)
        {
            const auto selected = completions_account_index == account_index;
            if (ImGui::Selectable(accounts[account_index].first.c_str(), selected) && !selected)
            {
                completions_account_index = account_index;
            }
            if (selected)
                ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    const auto &selected_key = accounts[completions_account_index].second;

    if (loaded_completions_account_key != selected_key)
    {
        loaded_completions_account_key = selected_key;
        weekly_loaded = false;
        weekly_error.clear();
        weekly_strikes_error.clear();
        wizard_vault_weekly_error.clear();
        raid_wings.clear();
        dungeon_defs.clear();
        world_bosses.clear();
        cleared_raid_events.clear();
        cleared_strike_events.clear();
        cleared_dungeon_paths.clear();
        killed_world_bosses.clear();
        wizard_vault_weekly.clear();

        const auto cached = Settings::CompletionCaches.find(selected_key);
        if (cached != Settings::CompletionCaches.end())
        {
            raid_wings = cached->second.raid_wings;
            dungeon_defs = cached->second.dungeon_defs;
            world_bosses = cached->second.world_bosses;
            cleared_raid_events = cached->second.cleared_raid_events;
            cleared_strike_events = cached->second.cleared_strike_events;
            cleared_dungeon_paths = cached->second.cleared_dungeon_paths;
            killed_world_bosses = cached->second.killed_world_bosses;
            wizard_vault_weekly = cached->second.wizard_vault_weekly;
            weekly_loaded = true;
        }
    }

    if (selected_key.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "Set an API key for this account in the Settings tab to check its completions.");
    else
        queue_account_refresh(accounts, completions_account_index, weekly_requested, completions_refresh_queue, failed_completions_accounts);

    if (!weekly_requested && !completions_refresh_queue.empty())
    {
        std::tie(weekly_request_account_name, weekly_request_account_key) = completions_refresh_queue.front();
        completions_refresh_queue.erase(completions_refresh_queue.begin());

        const auto token = std::wstring(weekly_request_account_key.begin(), weekly_request_account_key.end());
        raids_def_future = HTTPClient::GetRequestAsync(L"https://api.guildwars2.com/v2/raids?ids=all");
        dungeons_def_future = HTTPClient::GetRequestAsync(L"https://api.guildwars2.com/v2/dungeons?ids=all");
        worldbosses_def_future = HTTPClient::GetRequestAsync(L"https://api.guildwars2.com/v2/worldbosses");
        account_raids_future = HTTPClient::GetRequestAsync(L"https://api.guildwars2.com/v2/account/raids?access_token=" + token);
        weekly_strikes_future = HTTPClient::GetRequestAsync(L"https://api.guildwars2.com/v2/account/achievements?id=9125&access_token=" + token);
        account_dungeons_future = HTTPClient::GetRequestAsync(L"https://api.guildwars2.com/v2/account/dungeons?access_token=" + token);
        account_worldbosses_future = HTTPClient::GetRequestAsync(L"https://api.guildwars2.com/v2/account/worldbosses?access_token=" + token);
        wizard_vault_weekly_future = HTTPClient::GetRequestAsync(L"https://api.guildwars2.com/v2/account/wizardsvault/weekly?access_token=" + token);
        weekly_requested = true;
        if (selected_key == weekly_request_account_key)
        {
            weekly_error.clear();
            weekly_strikes_error.clear();
            wizard_vault_weekly_error.clear();
        }
    }

    const auto report_failure = [&](std::string error)
    {
        if (selected_key == weekly_request_account_key)
            weekly_error = std::move(error);
        failed_completions_accounts.insert(weekly_request_account_name);
    };

    if (weekly_requested && raids_def_future.has_value() && dungeons_def_future.has_value() &&
        worldbosses_def_future.has_value() && account_raids_future.has_value() &&
        weekly_strikes_future.has_value() &&
        account_dungeons_future.has_value() && account_worldbosses_future.has_value() &&
        wizard_vault_weekly_future.has_value())
    {
        const auto ready = [](std::optional<std::future<std::string>> &f)
        { return f->wait_for(std::chrono::seconds(0)) == std::future_status::ready; };

        if (ready(raids_def_future) && ready(dungeons_def_future) && ready(worldbosses_def_future) &&
            ready(account_raids_future) && ready(weekly_strikes_future) &&
            ready(account_dungeons_future) && ready(account_worldbosses_future) &&
            ready(wizard_vault_weekly_future))
        {
            failed_completions_accounts.erase(weekly_request_account_name);
            try
            {
                CompletionCache refreshed;
                std::string refresh_error;
                for (const auto &raid : json::parse(raids_def_future->get()))
                    for (const auto &wing : raid.value("wings", json::array()))
                    {
                        RaidWing raid_wing{wing.value("id", std::string{}), {}};
                        for (const auto &event : wing.value("events", json::array()))
                        {
                            const auto event_id = event.value("id", std::string{});
                            const auto is_boss = event.value("type", std::string{}) == "Boss" &&
                                                 std::ranges::find(NON_BOSS_RAID_EVENTS, event_id) == NON_BOSS_RAID_EVENTS.end();
                            if (!event_id.empty())
                                raid_wing.events.push_back(RaidEvent{event_id, is_boss});
                        }
                        if (!raid_wing.events.empty())
                            refreshed.raid_wings.push_back(std::move(raid_wing));
                    }

                for (const auto &dungeon : json::parse(dungeons_def_future->get()))
                {
                    std::vector<std::string> paths;
                    for (const auto &path : dungeon.value("paths", json::array()))
                        paths.push_back(path.value("id", std::string{}));
                    refreshed.dungeon_defs.emplace_back(dungeon.value("id", std::string{}), std::move(paths));
                }

                for (const auto &id : json::parse(worldbosses_def_future->get()))
                    refreshed.world_bosses.push_back(id.get<std::string>());

                const auto acc_raids = json::parse(account_raids_future->get());
                if (acc_raids.is_array())
                    for (const auto &id : acc_raids)
                        refreshed.cleared_raid_events.insert(id.get<std::string>());
                else if (acc_raids.contains("text"))
                    refresh_error = acc_raids["text"].get<std::string>();

                const auto weekly_strikes = json::parse(weekly_strikes_future->get());
                if (!parse_weekly_strike_achievement(weekly_strikes, refreshed.cleared_strike_events))
                {
                    failed_completions_accounts.insert(weekly_request_account_name);
                    if (selected_key == weekly_request_account_key)
                        weekly_strikes_error = weekly_strikes.is_object()
                                                   ? weekly_strikes.value("text", "Unexpected weekly strike achievement response.")
                                                   : "Unexpected weekly strike achievement response.";
                    const auto cached = Settings::CompletionCaches.find(weekly_request_account_key);
                    if (cached != Settings::CompletionCaches.end())
                        refreshed.cleared_strike_events = cached->second.cleared_strike_events;
                }

                const auto acc_dungeons = json::parse(account_dungeons_future->get());
                if (acc_dungeons.is_array())
                    for (const auto &id : acc_dungeons)
                        refreshed.cleared_dungeon_paths.insert(id.get<std::string>());
                else if (acc_dungeons.contains("text") && refresh_error.empty())
                    refresh_error = acc_dungeons["text"].get<std::string>();

                const auto acc_worldbosses = json::parse(account_worldbosses_future->get());
                if (acc_worldbosses.is_array())
                    for (const auto &id : acc_worldbosses)
                        refreshed.killed_world_bosses.insert(id.get<std::string>());
                else if (acc_worldbosses.contains("text") && refresh_error.empty())
                    refresh_error = acc_worldbosses["text"].get<std::string>();

                const auto vault_weekly = json::parse(wizard_vault_weekly_future->get());
                if (vault_weekly.is_object() && vault_weekly.contains("objectives") && vault_weekly["objectives"].is_array())
                {
                    for (const auto &objective : vault_weekly["objectives"])
                    {
                        refreshed.wizard_vault_weekly.push_back(WizardVaultObjective{
                            .id = objective.value("id", 0),
                            .title = objective.value("title", std::string{}),
                            .track = objective.value("track", std::string{}),
                            .acclaim = objective.value("acclaim", 0),
                            .progress_current = objective.value("progress_current", 0),
                            .progress_complete = objective.value("progress_complete", 0),
                            .claimed = objective.value("claimed", false),
                        });
                    }
                }
                else
                {
                    failed_completions_accounts.insert(weekly_request_account_name);
                    if (selected_key == weekly_request_account_key)
                        wizard_vault_weekly_error = vault_weekly.value("text", "Unexpected Wizard's Vault response.");
                    const auto cached = Settings::CompletionCaches.find(weekly_request_account_key);
                    if (cached != Settings::CompletionCaches.end())
                        refreshed.wizard_vault_weekly = cached->second.wizard_vault_weekly;
                }

                if (refresh_error.empty())
                {
                    Settings::CompletionCaches[weekly_request_account_key] = refreshed;
                    Settings::Save(Globals::SettingsPath);

                    if (selected_key == weekly_request_account_key)
                    {
                        raid_wings = std::move(refreshed.raid_wings);
                        dungeon_defs = std::move(refreshed.dungeon_defs);
                        world_bosses = std::move(refreshed.world_bosses);
                        cleared_raid_events = std::move(refreshed.cleared_raid_events);
                        cleared_strike_events = std::move(refreshed.cleared_strike_events);
                        cleared_dungeon_paths = std::move(refreshed.cleared_dungeon_paths);
                        killed_world_bosses = std::move(refreshed.killed_world_bosses);
                        wizard_vault_weekly = std::move(refreshed.wizard_vault_weekly);
                        weekly_loaded = true;
                    }
                }
                else
                    report_failure(std::move(refresh_error));
            }
            catch (const std::exception &e)
            {
                report_failure(std::string("Failed to parse response: ") + e.what());
            }

            raids_def_future.reset();
            dungeons_def_future.reset();
            worldbosses_def_future.reset();
            account_raids_future.reset();
            weekly_strikes_future.reset();
            account_dungeons_future.reset();
            account_worldbosses_future.reset();
            wizard_vault_weekly_future.reset();
            weekly_requested = false;
            weekly_request_account_key.clear();
        }
    }

    ImGui::SameLine();
    if (weekly_requested)
        render_refresh_progress(completions_refresh_queue);
    else if (!weekly_error.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.0f, 0.0f, 1.0f), "%s", weekly_error.c_str());
    else if (!weekly_loaded && !selected_key.empty())
        ImGui::TextUnformatted("No saved completion data. Click Refresh to load it.");
    render_failed_accounts(failed_completions_accounts);

    if (!weekly_loaded)
        return;

    const auto pretty = [](const std::string &id)
    {
        std::string out;
        auto new_word = true;
        for (const char c : id)
        {
            if (c == '_')
            {
                out += ' ';
                new_word = true;
            }
            else
            {
                out += new_word ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c;
                new_word = false;
            }
        }
        return out;
    };

    const auto render_group = [&](const char *heading,
                                  const std::vector<std::pair<std::string, std::vector<std::string>>> &defs,
                                  const std::set<std::string> &cleared,
                                  const char *id_prefix)
    {
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "%s", heading);
        ImGui::Separator();

        for (const auto &[group_id, entries] : defs)
        {
            auto done_count = 0;
            for (const auto &entry : entries)
                if (cleared.count(entry) > 0)
                    ++done_count;

            const auto header = pretty(group_id) + " (" + std::to_string(done_count) + "/" + std::to_string(entries.size()) +
                                ")###" + id_prefix + group_id;
            if (!ImGui::CollapsingHeader(header.c_str()))
                continue;

            for (const auto &entry : entries)
            {
                const auto done = cleared.count(entry) > 0;
                ImGui::TextColored(done ? ImVec4(0.4f, 1.0f, 0.4f, 1.0f) : ImVec4(0.6f, 0.6f, 0.6f, 1.0f),
                                   "%s %s", done ? "[x]" : "[ ]", pretty(entry).c_str());
            }
        }
    };

    ImGui::Spacing();
    const auto vault_completed = std::count_if(wizard_vault_weekly.begin(), wizard_vault_weekly.end(), [](const WizardVaultObjective &objective)
                                               { return objective.progress_complete > 0 && objective.progress_current >= objective.progress_complete; });
    const auto vault_claimed = std::count_if(wizard_vault_weekly.begin(), wizard_vault_weekly.end(), [](const WizardVaultObjective &objective)
                                             { return objective.claimed; });
    const auto vault_header = "Wizard's Vault Weekly (" + std::to_string(vault_completed) + "/" +
                              std::to_string(wizard_vault_weekly.size()) + " complete, " +
                              std::to_string(vault_claimed) + " claimed)###WizardVaultWeeklyHeader";
    ImGui::SetNextItemOpen(false, ImGuiCond_Once);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.85f, 0.4f, 1.0f));
    const auto vault_expanded = ImGui::CollapsingHeader(vault_header.c_str());
    ImGui::PopStyleColor();
    if (vault_expanded)
    {
        ImGui::Separator();
        if (!wizard_vault_weekly_error.empty())
            ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "%s", wizard_vault_weekly_error.c_str());
        else if (wizard_vault_weekly.empty())
            ImGui::TextDisabled("No weekly objective data. Click Refresh to load it.");

        constexpr ImGuiTableFlags vault_flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable;
        if (!wizard_vault_weekly.empty() && ImGui::BeginTable("WizardVaultWeeklyTable", 5, vault_flags))
        {
            ImGui::TableSetupColumn("Objective", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Track", ImGuiTableColumnFlags_WidthFixed, 55.0f);
            ImGui::TableSetupColumn("Progress", ImGuiTableColumnFlags_WidthFixed, 75.0f);
            ImGui::TableSetupColumn("AA", ImGuiTableColumnFlags_WidthFixed, 40.0f);
            ImGui::TableSetupColumn("State", ImGuiTableColumnFlags_WidthFixed, 75.0f);
            ImGui::TableHeadersRow();

            for (const auto &objective : wizard_vault_weekly)
            {
                const auto complete = objective.progress_complete > 0 && objective.progress_current >= objective.progress_complete;
                const auto color = objective.claimed ? ImVec4(0.4f, 1.0f, 0.4f, 1.0f)
                                                     : complete ? ImVec4(1.0f, 0.85f, 0.4f, 1.0f)
                                                                : ImVec4(0.8f, 0.8f, 0.8f, 1.0f);
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextColored(color, "%s", objective.title.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(objective.track.c_str());
                ImGui::TableNextColumn();
                ImGui::Text("%d/%d", objective.progress_current, objective.progress_complete);
                ImGui::TableNextColumn();
                ImGui::Text("%d", objective.acclaim);
                ImGui::TableNextColumn();
                ImGui::TextColored(color, "%s", objective.claimed ? "Claimed" : complete ? "Ready" : "In progress");
            }

            ImGui::EndTable();
        }
    }

    const auto current_daily_bounties = current_daily_raid_bounties();
    const auto strike_is_cleared = [&](const StrikeEncounterDefinition &encounter)
    {
        return std::any_of(cleared_strike_events.begin(), cleared_strike_events.end(), [&](const std::string &event_id)
                           { return strike_encounter_id_matches(event_id, encounter); });
    };
    const auto strike_is_daily = [&](const StrikeEncounterDefinition &encounter)
    {
        return std::any_of(current_daily_bounties.begin(), current_daily_bounties.end(), [&](const DailyRaidBounty bounty)
                           { return raid_event_matches_bounty(encounter.id, bounty); });
    };
    const auto render_strike_category = [&](const char *name, const auto &encounters)
    {
        const auto done_count = std::count_if(encounters.begin(), encounters.end(), strike_is_cleared);
        const auto has_daily = std::any_of(encounters.begin(), encounters.end(), strike_is_daily);
        const auto header = std::string(name) + " (" + std::to_string(done_count) + "/" +
                            std::to_string(encounters.size()) + ")###strike_" + name;
        if (has_daily)
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.85f, 0.4f, 1.0f));
        const auto expanded = ImGui::CollapsingHeader(header.c_str());
        if (has_daily)
            ImGui::PopStyleColor();
        if (!expanded)
            return;

        for (const auto &encounter : encounters)
        {
            const auto done = strike_is_cleared(encounter);
            const auto daily = strike_is_daily(encounter);
            ImGui::TextColored(daily ? ImVec4(1.0f, 0.85f, 0.4f, 1.0f)
                                     : done ? ImVec4(0.4f, 1.0f, 0.4f, 1.0f)
                                            : ImVec4(0.6f, 0.6f, 0.6f, 1.0f),
                               "%s %s", done ? "[x]" : "[ ]", encounter.name);
        }
    };

    ImGui::Spacing();
    ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "Strike Raid Encounters (weekly reset)");
    ImGui::Separator();
    if (!weekly_strikes_error.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "%s", weekly_strikes_error.c_str());
    render_strike_category("IBS", IBS_STRIKE_ENCOUNTERS);
    render_strike_category("EOD", EOD_STRIKE_ENCOUNTERS);
    render_strike_category("SOTO", SOTO_STRIKE_ENCOUNTERS);
    render_strike_category("Others", OTHER_STRIKE_ENCOUNTERS);

    ImGui::Spacing();
    ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "Raids (weekly reset)");
    ImGui::Separator();
    const auto event_is_daily = [&](const RaidEvent &event)
    {
        return std::any_of(current_daily_bounties.begin(), current_daily_bounties.end(), [&](const DailyRaidBounty bounty)
                           { return raid_event_matches_bounty(event.id, bounty); });
    };
    for (const auto &wing : raid_wings)
    {
        auto done_count = 0;
        auto event_count = 0;
        for (const auto &event : wing.events)
        {
            if (!raid_event_counts(event))
                continue;
            ++event_count;
            if (cleared_raid_events.count(event.id) > 0)
                ++done_count;
        }

        if (event_count == 0)
            continue;

        const auto complete = raid_wing_complete(wing);
        const auto daily = std::any_of(wing.events.begin(), wing.events.end(), event_is_daily);
        const auto header = pretty(wing.id) + " (" + std::to_string(done_count) + "/" + std::to_string(event_count) +
                            ")###raid_" + wing.id;
        if (daily || complete)
            ImGui::PushStyleColor(ImGuiCol_Text, daily ? ImVec4(1.0f, 0.85f, 0.4f, 1.0f)
                                                       : ImVec4(0.4f, 1.0f, 0.4f, 1.0f));
        const auto expanded = ImGui::CollapsingHeader(header.c_str());
        if (daily || complete)
            ImGui::PopStyleColor();
        if (!expanded)
            continue;

        for (const auto &event : wing.events)
        {
            const auto done = cleared_raid_events.count(event.id) > 0;
            const auto daily_bounty = event_is_daily(event);
            ImGui::TextColored(daily_bounty ? ImVec4(1.0f, 0.85f, 0.4f, 1.0f)
                                            : done ? ImVec4(0.4f, 1.0f, 0.4f, 1.0f)
                                                   : ImVec4(0.6f, 0.6f, 0.6f, 1.0f),
                               "%s %s", done ? "[x]" : "[ ]", pretty(event.id).c_str());
        }
    }

    render_daily_raid_rotations(cleared_raid_events, cleared_strike_events);

    if (Settings::ShowDungeons)
        render_group("Dungeons (daily reset)", dungeon_defs, cleared_dungeon_paths, "dungeon_");

    if (Settings::ShowWorldBosses)
    {
        ImGui::Spacing();
        auto killed_count = 0;
        for (const auto &boss : world_bosses)
            if (killed_world_bosses.count(boss) > 0)
                ++killed_count;

        const auto header = "World Bosses (daily reset) (" + std::to_string(killed_count) + "/" +
                            std::to_string(world_bosses.size()) + ")###worldbosses";
        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "World Bosses (daily reset)");
        ImGui::Separator();
        if (ImGui::CollapsingHeader(header.c_str()))
            for (const auto &boss : world_bosses)
            {
                const auto done = killed_world_bosses.count(boss) > 0;
                ImGui::TextColored(done ? ImVec4(0.4f, 1.0f, 0.4f, 1.0f) : ImVec4(0.6f, 0.6f, 0.6f, 1.0f),
                                   "%s %s", done ? "[x]" : "[ ]", pretty(boss).c_str());
            }
    }
}

void Render::characters_child()
{
    /* main account first, then any secondary keys the user added in Settings */
    std::vector<std::pair<std::string, std::string>> accounts;
    accounts.emplace_back("Main", Settings::APIKey);
    for (const auto &account : Settings::SecondaryAPIKeys)
        accounts.emplace_back(account.name, account.api_key);

    if (characters_account_index >= static_cast<int>(accounts.size()))
        characters_account_index = 0;

    ImGui::TextUnformatted("Account");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(200.0f);
    if (ImGui::BeginCombo("##CharactersAccount", accounts[characters_account_index].first.c_str()))
    {
        for (auto account_index = 0; account_index < static_cast<int>(accounts.size()); ++account_index)
        {
            const auto selected = characters_account_index == account_index;
            if (ImGui::Selectable(accounts[account_index].first.c_str(), selected) && !selected)
                characters_account_index = account_index;
            if (selected)
                ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    const auto &selected_key = accounts[characters_account_index].second;

    if (loaded_characters_account_key != selected_key)
    {
        loaded_characters_account_key = selected_key;
        characters.clear();
        characters_loaded = false;
        characters_error.clear();

        const auto cached = Settings::CharacterCaches.find(selected_key);
        if (cached != Settings::CharacterCaches.end())
        {
            characters = cached->second;
            characters_loaded = true;
        }
        else if (!selected_key.empty() && (!characters_requested || characters_request_account_key != selected_key))
            characters_refresh_queue.insert(characters_refresh_queue.begin(), accounts[characters_account_index]);
    }

    if (selected_key.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "Set an API key for this account in the Settings tab to list its characters.");
    else
        queue_account_refresh(accounts, characters_account_index, characters_requested, characters_refresh_queue, failed_characters_accounts);

    if (!characters_requested && !characters_refresh_queue.empty())
    {
        std::tie(characters_request_account_name, characters_request_account_key) = characters_refresh_queue.front();
        characters_refresh_queue.erase(characters_refresh_queue.begin());

        const auto url = L"https://api.guildwars2.com/v2/characters?ids=all&access_token=" +
                         std::wstring(characters_request_account_key.begin(), characters_request_account_key.end());
        characters_future = HTTPClient::GetRequestAsync(url);
        characters_requested = true;
        if (selected_key == characters_request_account_key)
            characters_error.clear();
    }

    const auto report_failure = [&](std::string error)
    {
        if (selected_key == characters_request_account_key)
            characters_error = std::move(error);
        failed_characters_accounts.insert(characters_request_account_name);
    };

    ImGui::SameLine();
    if (characters_requested)
        render_refresh_progress(characters_refresh_queue);
    else if (!characters_error.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.0f, 0.0f, 1.0f), "%s", characters_error.c_str());
    render_failed_accounts(failed_characters_accounts);

    if (characters_future.has_value() &&
        characters_future->wait_for(std::chrono::seconds(0)) == std::future_status::ready)
    {
        failed_characters_accounts.erase(characters_request_account_name);
        try
        {
            const auto j = json::parse(characters_future->get());
            if (j.is_array())
            {
                std::vector<CharacterInfo> refreshed_characters;
                for (const auto &entry : j)
                {
                    CharacterInfo info;
                    info.name = entry.value("name", std::string{});
                    info.race = entry.value("race", std::string{});
                    info.profession = entry.value("profession", std::string{});
                    info.level = entry.value("level", 0);
                    info.age_seconds = entry.value("age", 0LL);
                    info.created = entry.value("created", std::string{});
                    info.deaths = entry.value("deaths", 0);

                    /* "bags" is only sent when the key carries the inventories scope */
                    if (entry.contains("bags") && entry["bags"].is_array())
                    {
                        info.has_inventory = true;
                        for (const auto &bag : entry["bags"])
                            if (!bag.is_null())
                                info.inventory_slots += bag.value("size", 0);
                    }

                    /* "equipment" needs the inventories or builds scope */
                    if (entry.contains("equipment") && entry["equipment"].is_array())
                    {
                        constexpr std::array<std::string_view, 3> TOOL_SLOTS = {"Sickle", "Axe", "Pick"};
                        info.has_equipment = true;
                        for (const auto &item : entry["equipment"])
                        {
                            const auto slot = std::ranges::find(TOOL_SLOTS, item.value("slot", std::string{}));
                            if (slot != TOOL_SLOTS.end())
                                info.gathering_tools[slot - TOOL_SLOTS.begin()] = item.value("id", 0);
                        }
                    }

                    for (const auto &craft : entry.value("crafting", json::array()))
                        info.crafting.push_back(CharacterCrafting{craft.value("discipline", std::string{}),
                                                                  craft.value("rating", 0),
                                                                  craft.value("active", false)});

                    refreshed_characters.push_back(std::move(info));
                }

                Settings::CharacterCaches[characters_request_account_key] = refreshed_characters;
                Settings::Save(Globals::SettingsPath);
                if (std::exchange(gathering_tools_failed, false))
                    requested_gathering_tools.clear();

                if (selected_key == characters_request_account_key)
                {
                    characters = std::move(refreshed_characters);
                    characters_loaded = true;
                }
            }
            else if (j.contains("text"))
                report_failure(j["text"].get<std::string>());
            else
                report_failure("Unexpected response from GW2 API.");
        }
        catch (const std::exception &e)
        {
            report_failure(std::string("Failed to parse response: ") + e.what());
        }
        characters_future.reset();
        characters_requested = false;
    }

    if (!characters_loaded)
        return;

    auto total_age = 0LL;
    auto total_deaths = 0LL;
    auto missing_inventory_scope = false;
    for (const auto &info : characters)
    {
        total_age += info.age_seconds;
        total_deaths += info.deaths;
        missing_inventory_scope = missing_inventory_scope || !info.has_inventory;
    }

    const auto deaths_per_hour = [](long long deaths, long long age_seconds)
    {
        return age_seconds > 0 ? static_cast<double>(deaths) * 3600.0 / static_cast<double>(age_seconds) : 0.0;
    };

    ImGui::Spacing();
    ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "%zu characters | %lldh played | %lld deaths | %.2f deaths/h",
                       characters.size(), total_age / 3600, total_deaths, deaths_per_hour(total_deaths, total_age));

    if (missing_inventory_scope)
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f),
                           "Inventory slots need an API key with the \"inventories\" scope.");

    ImGui::Spacing();

    /* the name column takes the remaining width, unless the columns have to be scrolled sideways */
    const auto is_narrow = ImGui::GetContentRegionAvail().x < characters_table_width;
    const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_Sortable | ImGuiTableFlags_ScrollY |
                                  (is_narrow ? ImGuiTableFlags_ScrollX : ImGuiTableFlags_None);
    const auto table_width = min(ImGui::GetContentRegionAvail().x, max(characters_table_width, 1000.0f));
    if (ImGui::BeginTable(is_narrow ? "CharactersTable" : "WideCharactersTable", 9, flags, ImVec2(table_width, 400.0f)))
    {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Name", (is_narrow ? ImGuiTableColumnFlags_WidthFixed : ImGuiTableColumnFlags_WidthStretch) | ImGuiTableColumnFlags_DefaultSort, 0.0f, 0);
        ImGui::TableSetupColumn("Lvl", ImGuiTableColumnFlags_WidthFixed, 0.0f, 1);
        ImGui::TableSetupColumn("Profession", ImGuiTableColumnFlags_WidthFixed, 0.0f, 2);
        ImGui::TableSetupColumn("Race", ImGuiTableColumnFlags_WidthFixed, 0.0f, 3);
        ImGui::TableSetupColumn("Played", ImGuiTableColumnFlags_WidthFixed, 0.0f, 4);
        ImGui::TableSetupColumn("Created", ImGuiTableColumnFlags_WidthFixed, 0.0f, 5);
        ImGui::TableSetupColumn("Deaths", ImGuiTableColumnFlags_WidthFixed, 0.0f, 6);
        ImGui::TableSetupColumn("Deaths/h", ImGuiTableColumnFlags_WidthFixed, 0.0f, 7);
        ImGui::TableSetupColumn("Slots", ImGuiTableColumnFlags_WidthFixed, 0.0f, 8);
        ImGui::TableHeadersRow();

        if (auto *sort_specs = ImGui::TableGetSortSpecs();
            sort_specs != nullptr && sort_specs->SpecsCount > 0)
        {
            const auto &spec = sort_specs->Specs[0];
            const auto compare = [&](const CharacterInfo &lhs, const CharacterInfo &rhs)
            {
                switch (spec.ColumnUserID)
                {
                case 1:
                    return lhs.level < rhs.level;
                case 2:
                    return lhs.profession < rhs.profession;
                case 3:
                    return lhs.race < rhs.race;
                case 4:
                    return lhs.age_seconds < rhs.age_seconds;
                case 5:
                    return lhs.created < rhs.created;
                case 6:
                    return lhs.deaths < rhs.deaths;
                case 7:
                    return deaths_per_hour(lhs.deaths, lhs.age_seconds) < deaths_per_hour(rhs.deaths, rhs.age_seconds);
                case 8:
                    return lhs.inventory_slots < rhs.inventory_slots;
                default:
                    return lhs.name < rhs.name;
                }
            };

            const auto ascending = spec.SortDirection == ImGuiSortDirection_Ascending;
            std::ranges::stable_sort(characters, [&](const CharacterInfo &lhs, const CharacterInfo &rhs)
                                     { return ascending ? compare(lhs, rhs) : compare(rhs, lhs); });
        }

        for (const auto &info : characters)
        {
            ImGui::TableNextRow();

            ImGui::TableNextColumn();
            ImGui::TextUnformatted(info.name.c_str());

            ImGui::TableNextColumn();
            ImGui::Text("%d", info.level);

            ImGui::TableNextColumn();
            ImGui::TextUnformatted(info.profession.c_str());

            ImGui::TableNextColumn();
            ImGui::TextUnformatted(info.race.c_str());

            ImGui::TableNextColumn();
            ImGui::Text("%lldh %lldm", info.age_seconds / 3600, (info.age_seconds % 3600) / 60);

            ImGui::TableNextColumn();
            ImGui::TextUnformatted(info.created.substr(0, 10).c_str());

            ImGui::TableNextColumn();
            ImGui::Text("%d", info.deaths);

            ImGui::TableNextColumn();
            if (info.age_seconds > 0)
                ImGui::Text("%.2f", deaths_per_hour(info.deaths, info.age_seconds));
            else
                ImGui::TextDisabled("-");

            ImGui::TableNextColumn();
            if (info.has_inventory)
                ImGui::Text("%d", info.inventory_slots);
            else
                ImGui::TextDisabled("-");
        }

        const auto *table = ImGui::GetCurrentContext()->CurrentTable;
        ImGui::EndTable();
        characters_table_width = table->ColumnsAutoFitWidth + ImGui::GetStyle().ScrollbarSize;
    }

    ImGui::Spacing();
    ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "Crafting");
    ImGui::Separator();

    for (const auto &info : characters)
    {
        if (info.crafting.empty())
            continue;

        ImGui::TextUnformatted(info.name.c_str());
        ImGui::SameLine(180.0f);
        for (auto craft_index = 0; craft_index < static_cast<int>(info.crafting.size()); ++craft_index)
        {
            const auto &craft = info.crafting[craft_index];
            if (craft_index > 0)
                ImGui::SameLine();
            /* inactive disciplines are still learned but cost gold to swap back in */
            if (craft.active)
                ImGui::Text("%s %d", craft.discipline.c_str(), craft.rating);
            else
                ImGui::TextDisabled("%s %d", craft.discipline.c_str(), craft.rating);
        }
    }

    render_infinite_gathering_tools();
}

void Render::update_infinite_gathering_tools()
{
    if (gathering_tools_future.has_value())
    {
        if (gathering_tools_future->wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return;

        try
        {
            const auto items = json::parse(gathering_tools_future->get());
            gathering_tools_failed = !items.is_array();
            if (items.is_array())
            {
                for (const auto &item : items)
                {
                    if (is_infinite_gathering_tool(item))
                        infinite_gathering_tools[item.value("id", 0)] = item.value("name", std::string{});
                }
            }
        }
        catch (const std::exception &)
        {
            gathering_tools_failed = true;
        }
        gathering_tools_future.reset();
    }

    std::wstring ids;
    for (const auto &info : characters)
    {
        for (const auto tool : info.gathering_tools)
        {
            if (tool != 0 && requested_gathering_tools.insert(tool).second)
                ids += (ids.empty() ? L"" : L",") + std::to_wstring(tool);
        }
    }
    if (!ids.empty())
        gathering_tools_future = HTTPClient::GetRequestAsync(L"https://api.guildwars2.com/v2/items?lang=en&ids=" + ids);
}

void Render::render_infinite_gathering_tools()
{
    update_infinite_gathering_tools();

    ImGui::Spacing();
    ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "Infinite Gathering Tools");
    ImGui::Separator();

    if (std::ranges::none_of(characters, &CharacterInfo::has_equipment))
    {
        ImGui::TextDisabled("Click Refresh to look up the equipped tools. The API key needs the \"inventories\" scope.");
        return;
    }
    if (gathering_tools_future.has_value())
    {
        ImGui::TextUnformatted("Loading...");
        return;
    }
    if (gathering_tools_failed)
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "Some tools could not be looked up. Click Refresh to try again.");

    const auto is_infinite = [&](const int tool)
    { return infinite_gathering_tools.contains(tool); };
    const auto has_infinite_tool = [&](const CharacterInfo &info)
    { return std::ranges::any_of(info.gathering_tools, is_infinite); };
    if (std::ranges::none_of(characters, has_infinite_tool))
    {
        ImGui::TextDisabled("No character has an infinite gathering tool equipped.");
        return;
    }

    constexpr ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg;
    if (ImGui::BeginTable("InfiniteGatheringToolsTable", 4, flags, ImVec2(min(ImGui::GetContentRegionAvail().x, 1000.0f), 0.0f)))
    {
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Harvesting", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Logging", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Mining", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();

        for (const auto &info : characters | std::views::filter(has_infinite_tool))
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(info.name.c_str());
            for (const auto tool : info.gathering_tools)
            {
                ImGui::TableNextColumn();
                if (is_infinite(tool))
                    ImGui::TextWrapped("%s", infinite_gathering_tools[tool].c_str());
                else
                    ImGui::TextDisabled("-");
            }
        }

        ImGui::EndTable();
    }
}

void Render::render_note_input(const std::string &account_name)
{
    auto &buffer = note_buffers[account_name];
    if (buffer.empty())
    {
        const auto note = SquadNotes::GetNote(account_name);
        buffer.assign(note.size() + NOTE_BUFFER_SIZE, '\0');
        std::ranges::copy(note, buffer.begin());
    }

    ImGui::PushID(input_generation);
    ImGui::PushID(account_name.c_str());
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##Note", "Add a note...", buffer.data(), buffer.size());
    if (ImGui::IsItemDeactivatedAfterEdit())
        SquadNotes::SetNote(account_name, buffer.data());
    ImGui::PopID();
    ImGui::PopID();
}

void Render::render_squad_notes_sync()
{
    const auto sync_enabled = !Settings::SquadNotesSyncFolder.empty();
    if (!ImGui::CollapsingHeader(sync_enabled ? "Sync with Friends (on)###SquadNotesSync" : "Sync with Friends (off)###SquadNotesSync"))
        return;

    const auto status = SquadNotesSync::GetStatus();
    if (status.removal_pending)
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "Your file could not be removed from the previous folder yet. Trying again...");

    if (FileDialog::IsOpen())
        ImGui::TextDisabled("Choosing...");
    else if (own_squad_notes_name().empty())
        ImGui::TextDisabled("Enter your name to choose a folder.");
    else
    {
        if (ImGui::Button(sync_enabled ? "Change Folder" : "Choose Shared Folder"))
        {
            picking_sync_folder = true;
            FileDialog::OpenFolder(L"Select the folder you share with your friends");
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Pick a OneDrive, Google Drive or Dropbox folder that all of you have access to.\nYour notes and how often you saw each account are shared there.");
    }

    if (!sync_enabled)
        return;

    ImGui::SameLine();
    if (ImGui::Button("Sync Now"))
        SquadNotesSync::SyncNow();
    ImGui::SameLine();
    if (ImGui::Button("Stop Sharing"))
    {
        SquadNotes::KeepSyncedNotes();
        Settings::SquadNotesSyncFolder.clear();
        Settings::Save(Globals::SettingsPath);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Turns the sync off and removes your file from the shared folder.\nThe notes of your friends stay in \"Merged Notes\".");

    ImGui::TextWrapped("Folder: %s", Settings::SquadNotesSyncFolder.c_str());

    if (!status.error.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "%s", status.error.c_str());
    if (status.last_sync.empty())
        return;

    std::string friends;
    for (const auto &name : status.friends)
        friends += (friends.empty() ? "" : ", ") + name;
    ImGui::TextWrapped("Last sync %s | %s", status.last_sync.c_str(),
                       friends.empty() ? "no friends in this folder yet" : ("Friends: " + friends).c_str());
    if (status.unreadable_files > 0)
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "%d file(s) in this folder cannot be read right now.", status.unreadable_files);
}

void Render::update_squad_notes_sync()
{
    auto config = std::array{Settings::SquadNotesSyncFolder, own_squad_notes_name(), Settings::SquadNotesId};
    /* wait until the name is typed to the end */
    if (config == applied_sync_config || ImGui::IsAnyItemActive())
        return;

    SquadNotesSync::Configure(config[0], config[1], config[2]);
    applied_sync_config = std::move(config);
}

void Render::render_squad_notes_sharing()
{
    static char own_name[64] = {};
    static bool own_name_initialized = false;
    if (!own_name_initialized)
    {
        strncpy_s(own_name, Settings::SquadNotesName.c_str(), _TRUNCATE);
        own_name_initialized = true;
    }

    if (FileDialog::IsOpen())
        ImGui::TextDisabled("Choosing a file...");
    else if (ImGui::Button("Merge"))
    {
        squad_notes_message.clear();
        picking_sync_folder = false;
        FileDialog::OpenJson(L"Select a squad notes file to merge");
    }
    else if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Add the notes from another player's file.\nThey are shown under that player's name and do not change your own notes.");

    ImGui::SameLine();
    if (ImGui::Button("Show My File"))
        show_own_squad_notes_file();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Create a file with your notes and show it in its folder, so you can send it to a friend.");

#ifdef GW2HB_DEBUG
    ImGui::SameLine();
    if (ImGui::Button("Add Blocked Players"))
        add_blocked_players();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Add the players on your block list in the game to your notes.\nPlayers who already have a note are not changed.");
#endif

    ImGui::SameLine();
    ImGui::TextUnformatted("Your name");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(160.0f);
    const auto account_name = own_account_name();
    if (ImGui::InputTextWithHint("##OwnSquadNotesName", account_name.empty() ? "Account or nickname" : account_name.c_str(), own_name, sizeof(own_name)))
        Settings::SquadNotesName = own_name;
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Your friends see your notes under this name.\nLeave it empty to use your account name.");
    if (ImGui::IsItemDeactivatedAfterEdit())
        Settings::Save(Globals::SettingsPath);

    if (!squad_notes_message.empty())
        ImGui::TextColored(squad_notes_message_is_error ? ImVec4(1.0f, 0.3f, 0.3f, 1.0f) : ImVec4(0.4f, 1.0f, 0.4f, 1.0f),
                           "%s", squad_notes_message.c_str());

    if (unnamed_notes.has_value())
    {
        ImGui::TextUnformatted("Whose notes are these?");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(160.0f);
        /* a new ID per file, because ImGui would keep the undo history of the previous name */
        ImGui::PushID(unnamed_notes_generation);
        ImGui::InputTextWithHint("##UnnamedNotesName", "Account or nickname", unnamed_notes_name, sizeof(unnamed_notes_name));
        ImGui::PopID();
        ImGui::SameLine();
        if (ImGui::Button("Merge##UnnamedNotes") && unnamed_notes_name[0] != '\0')
        {
            unnamed_notes->name = unnamed_notes_name;
            merge_squad_notes(std::move(*unnamed_notes));
            unnamed_notes.reset();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel##UnnamedNotes"))
            unnamed_notes.reset();
    }

    const auto people = SquadNotes::MergedPeople();
    if (!people.empty() && ImGui::CollapsingHeader(std::format("Merged Notes ({})###MergedSquadNotes", people.size()).c_str()))
    {
        for (std::size_t index = 0; index < people.size(); ++index)
        {
            ImGui::PushID(static_cast<int>(index));
            if (ImGui::SmallButton("Remove"))
                SquadNotes::RemoveMergedNotes(index);
            ImGui::PopID();
            ImGui::SameLine();
            ImGui::Text("%s | %zu note(s) | %s", people[index].name.c_str(), people[index].note_count, people[index].updated.c_str());
        }
    }

    render_squad_notes_sync();
}

void Render::show_own_squad_notes_file()
{
    ensure_squad_notes_id();
    const auto name = own_squad_notes_name();
    auto file_name = "gw2hb_notes_" + (name.empty() ? std::string("me") : name) + ".json";
    std::ranges::replace_if(file_name, [](const char character)
                            { return std::string_view("<>:\"/\\|?*").find(character) != std::string_view::npos; }, '_');

    auto path = Globals::SquadNotesPath.parent_path() / std::u8string(file_name.begin(), file_name.end());
    squad_notes_message_is_error = !SquadNotes::WriteSharedNotes(path, SquadNotes::OwnNotes(Settings::SquadNotesId, name));
    if (squad_notes_message_is_error)
    {
        squad_notes_message = "Your file could not be written.";
        return;
    }

    squad_notes_message.clear();
    /* explorer only accepts backslashes here */
    const auto arguments = L"/select,\"" + path.make_preferred().wstring() + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", arguments.c_str(), nullptr, SW_SHOWNORMAL);
}

void Render::add_blocked_players()
{
    const auto blocked_players = BlockList::Read();
    squad_notes_message_is_error = !blocked_players.has_value();
    if (!blocked_players.has_value())
    {
        squad_notes_message = "Block list not found. Enter a map first. If it stays like this, the game was updated.";
        return;
    }
    if (blocked_players->empty())
    {
        squad_notes_message = "Your block list is empty";
        return;
    }

    std::size_t added = 0;
    std::size_t with_note = 0;
    for (const auto &[account_name, nickname] : *blocked_players)
    {
        if (account_name.empty())
            continue;
        if (!SquadNotes::GetNote(account_name).empty())
        {
            ++with_note;
            continue;
        }

        SquadNotes::SetNote(account_name, nickname.empty() ? "Blocked" : std::format("Blocked ({})", nickname));
        note_buffers.erase(account_name);
        ++added;
    }
    ++input_generation;

    squad_notes_message = std::format("Added {} blocked player(s)", added);
    if (with_note > 0)
        squad_notes_message += std::format(", {} already had a note", with_note);
    if (const auto without_name = blocked_players->size() - added - with_note; without_name > 0)
        squad_notes_message += std::format(", {} without a known name", without_name);
}

void Render::merge_squad_notes(SharedNotes shared)
{
    const auto name = shared.name;
    const auto note_count = SquadNotes::CountTexts(shared);
    squad_notes_message_is_error = !SquadNotes::AddMergedNotes(std::move(shared));
    squad_notes_message = squad_notes_message_is_error ? std::format("You already have newer notes from {}.", name)
                                                       : std::format("Merged {} player note(s) from {}", note_count, name);
}

void Render::apply_picked_squad_notes_path()
{
    const auto path = FileDialog::TakeResult();
    if (!path.has_value())
        return;

    if (picking_sync_folder)
    {
        const auto folder = path->u8string();
        Settings::SquadNotesSyncFolder.assign(folder.begin(), folder.end());
        ensure_squad_notes_id();
        Settings::Save(Globals::SettingsPath);
        return;
    }

    unnamed_notes.reset();
    squad_notes_message_is_error = true;
    std::error_code error;
    auto shared = SquadNotes::ReadSharedNotes(*path);
    if (!shared.has_value())
        squad_notes_message = "That file is not a valid squad notes file.";
    else if (std::filesystem::equivalent(*path, Globals::SquadNotesPath, error) ||
             (!shared->id.empty() && shared->id == Settings::SquadNotesId))
        squad_notes_message = "That is your own file.";
    else if (SquadNotes::CountTexts(*shared) == 0)
        squad_notes_message = "No squad notes found in that file.";
    else if (!shared->name.empty())
        merge_squad_notes(std::move(*shared));
    else
    {
        squad_notes_message.clear();
        unnamed_notes = std::move(shared);
        unnamed_notes_name[0] = '\0';
        ++unnamed_notes_generation;
    }
}

void Render::squad_notes_child()
{
    const auto *rtapi = Globals::RTAPIData;
    const auto rtapi_available = rtapi != nullptr && rtapi->GameBuild != 0;

    if (!rtapi_available)
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f),
                           "RTAPI is not loaded - squad members can only be tracked while it is running.");

    const auto squad = SquadNotes::CurrentSquad();
    const auto own_notes = SquadNotes::AllNotes();
    const auto friend_notes = SquadNotes::AllFriendNotes();
    const auto shared_notes = [&](const std::string &account_name)
    {
        const auto shared = friend_notes.find(account_name);
        return shared != friend_notes.end() ? shared->second : std::vector<FriendNote>{};
    };
    const char *group_label = "Group";
    if (rtapi_available)
    {
        switch (rtapi->GroupType)
        {
        case RTAPI::EGroupType::Party:
            group_label = "Party";
            break;
        case RTAPI::EGroupType::RaidSquad:
        case RTAPI::EGroupType::Squad:
            group_label = "Squad";
            break;
        default:
            group_label = "Solo";
            break;
        }
    }

    const auto reported_count = rtapi_available ? static_cast<int>(rtapi->GroupMemberCount) : 0;
    ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "%s | %zu tracked / %d reported members",
                       group_label, squad.size(), reported_count);

    /* RTAPI only announces members that join after the addon subscribed, so members who were
       already grouped up before that never show up until they rejoin. */
    if (rtapi_available && reported_count > static_cast<int>(squad.size()))
        ImGui::TextDisabled("Members who joined before GW2HB loaded are not tracked until they rejoin.");

    ImGui::Spacing();

    constexpr ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY;
    constexpr auto min_table_height = 120.0f;
    const auto tables_height = ImGui::GetContentRegionAvail().y - squad_notes_controls_height;
    const auto squad_table_height = show_all_account_notes ? (std::min)(tables_height / 2.0f, 260.0f) : tables_height;
    if (squad.empty())
    {
        ImGui::TextDisabled("Nobody in the squad right now.");
    }
    else if (ImGui::BeginTable("SquadNotesTable", 6, flags, ImVec2(0.0f, (std::max)(squad_table_height, min_table_height))))
    {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Sub", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Account", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Character", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("From", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Seen", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Note", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();

        auto account_index = 0;
        for (const auto &member : squad)
        {
            next_note_row(account_index);
            ImGui::TableNextColumn();
            if (member.subgroup > 0)
                ImGui::Text("%d", member.subgroup);
            else
                ImGui::TextUnformatted("-");

            ImGui::TableNextColumn();
            if (member.is_commander)
                ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "%s", member.account_name.c_str());
            else if (member.is_self)
                ImGui::TextColored(ImVec4(0.5f, 0.8f, 1.0f, 1.0f), "%s", member.account_name.c_str());
            else
                ImGui::TextUnformatted(member.account_name.c_str());
            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                ImGui::SetClipboardText(member.account_name.c_str());

            ImGui::TableNextColumn();
            ImGui::TextUnformatted(member.character_name.c_str());

            ImGui::TableNextColumn();
            ImGui::TextUnformatted("You");

            ImGui::TableNextColumn();
            const auto own_note = own_notes.find(member.account_name);
            ImGui::Text("%dx", own_note != own_notes.end() ? own_note->second.times_seen : 0);

            ImGui::TableNextColumn();
            render_note_input(member.account_name);

            for (const auto &friend_note : shared_notes(member.account_name))
            {
                next_note_row(account_index);
                ImGui::TableSetColumnIndex(3);
                render_friend_name(friend_note);
                ImGui::TableNextColumn();
                ImGui::Text("%dx", friend_note.entry.times_seen);
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%s", friend_note.entry.note.c_str());
            }
            ++account_index;
        }

        ImGui::EndTable();
    }

    const auto controls_start = ImGui::GetCursorPosY();
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::Checkbox("Show all saved accounts", &show_all_account_notes);
    ImGui::SameLine();
    render_squad_notes_sharing();
    squad_notes_controls_height = ImGui::GetCursorPosY() - controls_start;

    if (!show_all_account_notes)
        return;

    static char account_filter[64] = {};
    static char new_account[64] = {};

    ImGui::TextUnformatted("Search");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(200.0f);
    ImGui::InputText("##AccountNoteFilter", account_filter, sizeof(account_filter));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(160.0f);
    ImGui::InputTextWithHint("##NewAccountNote", "Account.1234", new_account, sizeof(new_account));
    ImGui::SameLine();
    if (ImGui::Button("Add##AccountNote") && new_account[0] != '\0')
    {
        SquadNotes::AddAccount(new_account);
        new_account[0] = '\0';
    }

    const auto to_lower = [](std::string value)
    {
        std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c)
                       { return static_cast<char>(std::tolower(c)); });
        return value;
    };
    const auto filter = to_lower(account_filter);

    auto all_notes = own_notes;
    for (const auto &[account_name, shared] : friend_notes)
    {
        if (std::ranges::any_of(shared, [](const FriendNote &friend_note)
                                { return !friend_note.entry.note.empty(); }))
            all_notes.try_emplace(account_name);
    }
    std::string account_to_remove;

    squad_notes_controls_height = ImGui::GetCursorPosY() - controls_start;
    if (ImGui::BeginTable("AllAccountNotesTable", 6, flags, ImVec2(0.0f, (std::max)(ImGui::GetContentRegionAvail().y, min_table_height))))
    {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Account", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("From", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Last Seen", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Seen", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Note", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("##Actions", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableHeadersRow();

        auto account_index = 0;
        for (const auto &[account_name, note] : all_notes)
        {
            if (!filter.empty() && to_lower(account_name).find(filter) == std::string::npos)
                continue;

            next_note_row(account_index);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(account_name.c_str());
            if (ImGui::IsItemHovered() && !note.last_character.empty())
            {
                ImGui::BeginTooltip();
                ImGui::Text("Last character: %s\nSeen %d time(s)", note.last_character.c_str(), note.times_seen);
                ImGui::EndTooltip();
            }

            ImGui::TableNextColumn();
            ImGui::TextUnformatted("You");

            ImGui::TableNextColumn();
            ImGui::TextUnformatted(note.last_seen.c_str());

            ImGui::TableNextColumn();
            ImGui::Text("%dx", note.times_seen);

            ImGui::TableNextColumn();
            render_note_input(account_name);

            ImGui::TableNextColumn();
            if (own_notes.contains(account_name) && ImGui::SmallButton(("Remove##" + account_name).c_str()))
                account_to_remove = account_name;

            for (const auto &friend_note : shared_notes(account_name))
            {
                next_note_row(account_index);
                ImGui::TableSetColumnIndex(1);
                render_friend_name(friend_note);
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(friend_note.entry.last_seen.c_str());
                ImGui::TableNextColumn();
                ImGui::Text("%dx", friend_note.entry.times_seen);
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%s", friend_note.entry.note.c_str());
            }
            ++account_index;
        }

        ImGui::EndTable();
    }

    if (!account_to_remove.empty())
    {
        SquadNotes::RemoveAccount(account_to_remove);
        note_buffers.erase(account_to_remove);
        /* new IDs for the note fields, because ImGui would apply the undo history of the removed text to the empty one */
        ++input_generation;
    }
}

void Render::request_minis()
{
    const auto token = std::wstring(Settings::APIKey.begin(), Settings::APIKey.end());
    account_minis_future = HTTPClient::GetRequestAsync(L"https://api.guildwars2.com/v2/account/minis?access_token=" + token);
    minis_def_future = HTTPClient::GetRequestAsync(L"https://api.guildwars2.com/v2/minis?lang=en&ids=all");
    mini_collections_future = HTTPClient::GetRequestAsync(MINI_COLLECTIONS_URL);
    mini_price_futures.clear();
    locked_minis.clear();
    mini_collections.clear();
    account_bound_minis.clear();
    unlocked_minis.clear();
    minis_loaded = false;
    mini_prices_incomplete = false;
    minis_error.clear();
}

void Render::store_minis()
{
    if (minis_loaded)
        return;

    if (account_minis_future.has_value() && minis_def_future.has_value())
    {
        if (!is_ready(*account_minis_future) || !is_ready(*minis_def_future))
            return;

        try
        {
            const auto account_json = json::parse(account_minis_future->get());
            const auto minis_json = json::parse(minis_def_future->get());
            if (account_json.is_array() && minis_json.is_array())
            {
                const auto owned = account_json.get<std::set<int>>();
                for (const auto &mini : minis_json)
                {
                    /* the API lists unreleased minis with placeholder names like "((208738))" */
                    auto name = mini.value("name", std::string{});
                    if (name.empty() || name.starts_with("(("))
                        continue;

                    if (owned.contains(mini.value("id", 0)))
                        unlocked_minis.push_back(std::move(name));
                    else
                        locked_minis.push_back(MiniEntry{mini.value("id", 0), mini.value("item_id", 0), std::move(name)});
                }
                std::ranges::sort(unlocked_minis);

                for (size_t start = 0; start < locked_minis.size(); start += MINI_PRICE_BATCH_SIZE)
                {
                    std::wstring ids;
                    for (size_t i = start; i < locked_minis.size() && i < start + MINI_PRICE_BATCH_SIZE; ++i)
                    {
                        if (!ids.empty())
                            ids += L",";
                        ids += std::to_wstring(locked_minis[i].item_id);
                    }
                    mini_price_futures.push_back(HTTPClient::GetRequestAsync(L"https://api.guildwars2.com/v2/commerce/prices?ids=" + ids));
                }
            }
            else
            {
                const auto &response = account_json.is_array() ? minis_json : account_json;
                minis_error = response.value("text", std::string{"Unexpected response from GW2 API."});
            }
        }
        catch (const std::exception &e)
        {
            minis_error = std::string("Failed to parse response: ") + e.what();
        }

        account_minis_future.reset();
        minis_def_future.reset();
        minis_loaded = !minis_error.empty();
        return;
    }

    if (!mini_collections_future.has_value() || !is_ready(*mini_collections_future) || !std::ranges::all_of(mini_price_futures, is_ready))
        return;

    const auto collection_names = parse_mini_collections(mini_collections_future->get());
    mini_collections_future.reset();

    std::map<std::string, LockedCollection> collections;
    for (size_t batch = 0; batch < mini_price_futures.size(); ++batch)
    {
        std::map<int, std::pair<int, int>> prices;
        auto answered = false;
        try
        {
            const auto response = json::parse(mini_price_futures[batch].get());
            if (response.is_array())
            {
                for (const auto &entry : response)
                    prices[entry.value("id", 0)] = {entry.at("buys").value("unit_price", 0), entry.at("sells").value("unit_price", 0)};
                answered = true;
            }
            else
                answered = response.value("text", std::string{}) == "all ids provided are invalid";
        }
        catch (const std::exception &)
        {
            /* handled below like any other batch without an answer */
        }
        if (!answered)
            mini_prices_incomplete = true;

        /* the API has a price entry for every tradeable item, so a mini without one is account bound */
        const auto start = batch * MINI_PRICE_BATCH_SIZE;
        for (size_t i = start; i < locked_minis.size() && i < start + MINI_PRICE_BATCH_SIZE; ++i)
        {
            auto &mini = locked_minis[i];
            const auto price = prices.find(mini.item_id);
            if (price == prices.end() && answered)
            {
                account_bound_minis.push_back(std::move(mini.name));
                continue;
            }

            const auto collection_name = collection_names.find(mini.id);
            const auto name = collection_name != collection_names.end() ? collection_name->second
                              : collection_names.empty()                ? std::string{"All Minis"}
                                                                        : std::string{"Other Minis"};
            const auto [buy_order, instant_buy] = price != prices.end() ? price->second : std::pair{0, 0};
            auto &collection = collections.try_emplace(name, LockedCollection{name}).first->second;
            add_needed_row(collection, NeededRow{std::move(mini.name), buy_order, instant_buy, price != prices.end()});
        }
    }
    mini_price_futures.clear();
    locked_minis.clear();

    for (auto &collection : collections | std::views::values)
        mini_collections.push_back(std::move(collection));
    std::ranges::sort(account_bound_minis);
    minis_loaded = true;
}

void Render::render_minis()
{
    size_t tradeable_count = 0;
    long long total_buy_order = 0;
    long long total_instant_buy = 0;
    for (const auto &collection : mini_collections)
    {
        tradeable_count += collection.rows.size();
        total_buy_order += collection.total_buy_order;
        total_instant_buy += collection.total_instant_buy;
    }

    const auto status = !minis_loaded          ? std::string{"loading"}
                        : !minis_error.empty() ? std::string{"error"}
                                               : std::to_string(tradeable_count + account_bound_minis.size()) + " missing";
    if (!render_section_header("Minis (" + status + ")###Minis", MINIS_SECTION_COLOR))
        return;

    if (!minis_loaded)
    {
        ImGui::TextUnformatted("Loading...");
        return;
    }

    if (!minis_error.empty())
    {
        ImGui::TextColored(ImVec4(1.0f, 0.0f, 0.0f, 1.0f), "%s", minis_error.c_str());
        return;
    }

    if (mini_prices_incomplete)
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "Some prices could not be loaded. Account bound minis may be listed as tradeable.");

    ImGui::Indent();
    ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "All tradeable minis  Order: %s | Insta: %s | Diff: %s",
                       coins_str(total_buy_order).c_str(), coins_str(total_instant_buy).c_str(),
                       signed_coins_str(total_instant_buy - total_buy_order).c_str());
    ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.5f, 1.0f), "Tradeable (%zu)", tradeable_count);
    ImGui::Separator();

    sort_collections(mini_collections);
    for (const auto &collection : mini_collections)
        render_locked_collection(collection, false);

    const auto render_name_list = [&](const std::string &label, const char *id, const std::vector<std::string> &names)
    {
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        if (!ImGui::CollapsingHeader((label + " (" + std::to_string(names.size()) + ")###" + id).c_str()))
            return;

        constexpr ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY;
        ImGui::PushID(id);
        if (ImGui::BeginTable("NameTable", 1, flags, ImVec2(0.0f, 300.0f)))
        {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Mini", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableHeadersRow();

            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(names.size()));
            while (clipper.Step())
            {
                for (auto index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index)
                {
                    const auto &name = names[static_cast<size_t>(index)];
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(name.c_str());
                    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                    {
                        ImGui::SetClipboardText(name.c_str());
                        copied_name_until = std::chrono::steady_clock::now() + std::chrono::seconds(1);
                        copied_name_popup_requested = true;
                    }
                }
            }

            end_table_with_pinned_header();
        }
        ImGui::PopID();
    };
    render_name_list("Account Bound", "AccountBoundMinis", account_bound_minis);
    render_name_list("Unlocked", "UnlockedMinis", unlocked_minis);
    ImGui::Unindent();
}

void Render::sort_collections(std::vector<LockedCollection> &collections) const
{
    const auto sort_value = [this](const LockedCollection &entry) -> long long
    {
        switch (collection_sort)
        {
        case CollectionSort::BuyOrder:
            return entry.total_buy_order;
        case CollectionSort::ItemsNeeded:
            return static_cast<long long>(entry.rows.size());
        case CollectionSort::TotalDiff:
            return entry.total_instant_buy - entry.total_buy_order;
        case CollectionSort::InstantBuy:
        default:
            return entry.total_instant_buy;
        }
    };
    std::stable_sort(collections.begin(), collections.end(),
                     [&](const LockedCollection &lhs, const LockedCollection &rhs)
                     {
                         return collections_sort_ascending
                                    ? sort_value(lhs) < sort_value(rhs)
                                    : sort_value(lhs) > sort_value(rhs);
                     });
}

void Render::render_locked_collection(const LockedCollection &entry, const bool can_skip)
{
    const auto diff_total = entry.total_instant_buy - entry.total_buy_order;
    const auto header = entry.name + "  (" + std::to_string(entry.rows.size()) + ")  Order: " +
                        coins_str(entry.total_buy_order) + " | Insta: " + coins_str(entry.total_instant_buy) +
                        " | Diff: " + signed_coins_str(diff_total) + "###" + entry.name;
    if (!ImGui::CollapsingHeader(header.c_str()))
        return;

    auto rows = entry.rows;
    const auto sort_value = [this](const NeededRow &row) -> long long
    {
        switch (collection_sort)
        {
        case CollectionSort::BuyOrder:
            return row.buy_order;
        case CollectionSort::ItemsNeeded:
            return row.has_price ? static_cast<long long>(row.name.size()) : 0;
        case CollectionSort::TotalDiff:
            return static_cast<long long>(row.instant_buy) - row.buy_order;
        case CollectionSort::InstantBuy:
        default:
            return row.instant_buy;
        }
    };
    const auto sort_row = [&](const NeededRow &lhs, const NeededRow &rhs)
    {
        const auto lhs_value = sort_value(lhs);
        const auto rhs_value = sort_value(rhs);
        if ((lhs_value == 0) != (rhs_value == 0))
            return rhs_value == 0;
        if (lhs_value == rhs_value)
            return lhs.name < rhs.name;
        return collections_sort_ascending ? lhs_value < rhs_value : lhs_value > rhs_value;
    };
    std::stable_sort(rows.begin(), rows.end(), sort_row);

    ImGui::Spacing();
    if (can_skip && ImGui::SmallButton(("Skip##" + entry.name).c_str()))
    {
        Settings::SkippedCollections.insert(entry.name);
        Settings::Save(Globals::SettingsPath);
    }

    const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg;
    if (ImGui::BeginTable(("NeededItems##" + entry.name).c_str(), 4, flags))
    {
        ImGui::TableSetupColumn("Item", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Buy Order", ImGuiTableColumnFlags_WidthFixed, 120.0f);
        ImGui::TableSetupColumn("Instant Buy", ImGuiTableColumnFlags_WidthFixed, 120.0f);
        ImGui::TableSetupColumn("Diff", ImGuiTableColumnFlags_WidthFixed, 120.0f);
        ImGui::TableHeadersRow();

        for (const auto &row : rows)
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(row.name.c_str());
            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            {
                ImGui::SetClipboardText(row.name.c_str());
                copied_name_until = std::chrono::steady_clock::now() + std::chrono::seconds(1);
                copied_name_popup_requested = true;
            }

            ImGui::TableNextColumn();
            if (row.buy_order > 0)
                ImGui::TextUnformatted(collection_price_to_string(row.buy_order).c_str());
            else
                ImGui::TextUnformatted("-");

            ImGui::TableNextColumn();
            if (row.instant_buy > 0)
                ImGui::TextUnformatted(collection_price_to_string(row.instant_buy).c_str());
            else
                ImGui::TextUnformatted("-");

            ImGui::TableNextColumn();
            if (row.buy_order > 0 && row.instant_buy > 0)
            {
                const auto diff = static_cast<long long>(row.instant_buy) - row.buy_order;
                ImGui::TextUnformatted(signed_coins_str(diff).c_str());
            }
            else
                ImGui::TextUnformatted("-");
        }

        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "Total");
        ImGui::TableNextColumn();
        {
            const auto value = collection_price_to_string(static_cast<int>(entry.total_buy_order));
            ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "%s", value.c_str());
        }
        ImGui::TableNextColumn();
        {
            const auto value = collection_price_to_string(static_cast<int>(entry.total_instant_buy));
            ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "%s", value.c_str());
        }
        ImGui::TableNextColumn();
        {
            const auto diff = entry.total_instant_buy - entry.total_buy_order;
            ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "%s", signed_coins_str(diff).c_str());
        }

        end_table_with_pinned_header();
    }
}

void Render::collections_child()
{
    if (!account_skins_requested)
    {
        if (Settings::APIKey.empty())
        {
            ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "Set an API key in the Settings tab to check collections.");
            return;
        }
        const auto url = L"https://api.guildwars2.com/v2/account/skins?access_token=" +
                         std::wstring(Settings::APIKey.begin(), Settings::APIKey.end());
        account_skins_future = HTTPClient::GetRequestAsync(url);
        account_skins_requested = true;
        account_skins_loaded = false;
        account_skins_error.clear();
        request_minis();
    }

    store_minis();

    if (account_skins_future.has_value() &&
        account_skins_future->wait_for(std::chrono::seconds(0)) == std::future_status::ready)
    {
        try
        {
            const auto j = json::parse(account_skins_future->get());
            if (j.is_array())
            {
                unlocked_skins.clear();
                for (const auto &id : j)
                    unlocked_skins.insert(id.get<int>());

                /* only evaluate collections not already known finished, then persist the result */
                auto newly_finished = false;
                for (const auto &[name, skin_ids] : CollectionSkins::COLLECTIONS)
                {
                    if (Settings::FinishedCollections.count(name) > 0 || Settings::SkippedCollections.count(name) > 0)
                        continue;
                    const auto complete = !skin_ids.empty() &&
                                          std::all_of(skin_ids.begin(), skin_ids.end(),
                                                      [this](const auto &skin)
                                                      { return unlocked_skins.count(skin.first) > 0; });
                    if (complete)
                    {
                        Settings::FinishedCollections.insert(name);
                        newly_finished = true;
                    }
                }
                if (newly_finished)
                    Settings::Save(Globals::SettingsPath);
            }
            else if (j.contains("text"))
                account_skins_error = j["text"].get<std::string>();
            else
                account_skins_error = "Unexpected response from GW2 API.";
        }
        catch (const std::exception &e)
        {
            account_skins_error = std::string("Failed to parse response: ") + e.what();
        }
        account_skins_future.reset();
        account_skins_loaded = true;
    }

    /* Fetch trading-post prices for the buyable items behind every still-locked skin. */
    if (account_skins_loaded && account_skins_error.empty() && !collection_prices_requested)
    {
        collection_item_prices.clear();
        collection_price_futures.clear();

        std::set<int> needed_items;
        for (const auto &[name, skin_ids] : CollectionSkins::COLLECTIONS)
        {
            if (Settings::FinishedCollections.count(name) > 0 || Settings::SkippedCollections.count(name) > 0)
                continue;
            for (const auto &[skin_id, skin_name] : skin_ids)
            {
                if (unlocked_skins.count(skin_id) > 0)
                    continue;
                const auto item_it = CollectionSkins::SKIN_TO_ITEM.find(skin_id);
                if (item_it != CollectionSkins::SKIN_TO_ITEM.end())
                    needed_items.insert(item_it->second);
            }
        }

        const std::vector<int> ids(needed_items.begin(), needed_items.end());
        constexpr size_t batch_size = 200;
        for (size_t start = 0; start < ids.size(); start += batch_size)
        {
            std::string id_param;
            for (size_t i = start; i < ids.size() && i < start + batch_size; ++i)
            {
                if (!id_param.empty())
                    id_param += ",";
                id_param += std::to_string(ids[i]);
            }
            const auto url = L"https://api.guildwars2.com/v2/commerce/prices?ids=" +
                             std::wstring(id_param.begin(), id_param.end());
            collection_price_futures.push_back(HTTPClient::GetRequestAsync(url));
        }

        collection_prices_requested = true;
        collection_prices_loaded = collection_price_futures.empty();
    }

    if (collection_prices_requested && !collection_prices_loaded)
    {
        const auto all_ready = std::all_of(collection_price_futures.begin(), collection_price_futures.end(),
                                           [](std::future<std::string> &f)
                                           { return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
        if (all_ready)
        {
            for (auto &f : collection_price_futures)
            {
                try
                {
                    const auto j = json::parse(f.get());
                    if (!j.is_array())
                        continue;
                    for (const auto &entry : j)
                    {
                        const auto id = entry.value("id", 0);
                        const auto buy = entry.contains("buys") && !entry["buys"].is_null()
                                             ? entry["buys"].value("unit_price", 0)
                                             : 0;
                        const auto sell = entry.contains("sells") && !entry["sells"].is_null()
                                              ? entry["sells"].value("unit_price", 0)
                                              : 0;
                        collection_item_prices[id] = {buy, sell};
                    }
                }
                catch (const std::exception &)
                {
                    /* skip a malformed price batch; remaining items just show as unavailable */
                }
            }
            collection_price_futures.clear();
            collection_prices_loaded = true;
        }
    }

    if (ImGui::Button("Check for newly finished"))
    {
        account_skins_requested = false;
        collection_prices_requested = false;
        collection_prices_loaded = false;
    }

    ImGui::SameLine();
    if (!account_skins_loaded)
        ImGui::TextUnformatted("Loading...");
    else if (!account_skins_error.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.0f, 0.0f, 1.0f), "%s", account_skins_error.c_str());

    if (CollectionSkins::COLLECTIONS.empty())
    {
        ImGui::TextUnformatted("No collection data. Run scripts/scrape_bl_collections.py to populate it.");
        ImGui::Spacing();
        render_minis();
        return;
    }

    std::vector<const decltype(CollectionSkins::COLLECTIONS)::value_type *> done;
    std::vector<const decltype(CollectionSkins::COLLECTIONS)::value_type *> not_done;
    std::vector<const decltype(CollectionSkins::COLLECTIONS)::value_type *> skipped;
    for (const auto &collection : CollectionSkins::COLLECTIONS)
    {
        if (Settings::SkippedCollections.count(collection.first) > 0)
        {
            skipped.push_back(&collection);
            continue;
        }

        const auto finished = Settings::FinishedCollections.count(collection.first) > 0;
        (finished ? done : not_done).push_back(&collection);
    }

    std::vector<LockedCollection> priced;
    std::vector<LockedCollection> no_price;
    for (const auto *collection : not_done)
    {
        LockedCollection entry{collection->first};
        for (const auto &[skin_id, skin_name] : collection->second)
        {
            if (unlocked_skins.count(skin_id) > 0)
                continue;

            NeededRow row{skin_name, 0, 0, false};
            const auto item_it = CollectionSkins::SKIN_TO_ITEM.find(skin_id);
            if (item_it != CollectionSkins::SKIN_TO_ITEM.end())
            {
                const auto price_it = collection_item_prices.find(item_it->second);
                if (price_it != collection_item_prices.end())
                {
                    row.buy_order = price_it->second.first;
                    row.instant_buy = price_it->second.second;
                    row.has_price = true;
                }
            }
            add_needed_row(entry, std::move(row));
        }
        (entry.has_any_price ? priced : no_price).push_back(std::move(entry));
    }

    sort_collections(priced);
    sort_collections(no_price);

    long long grand_total_buy_order = 0;
    long long grand_total_instant_buy = 0;
    long long grand_total_diff = 0;
    for (const auto &entry : priced)
    {
        grand_total_buy_order += entry.total_buy_order;
        grand_total_instant_buy += entry.total_instant_buy;
        grand_total_diff += entry.total_instant_buy - entry.total_buy_order;
    }

    ImGui::TextUnformatted("Sort:");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(130.0f);
    constexpr std::array sort_options = {
        std::pair{CollectionSort::InstantBuy, "Insta buy"},
        std::pair{CollectionSort::BuyOrder, "Order"},
        std::pair{CollectionSort::ItemsNeeded, "Items needed"},
        std::pair{CollectionSort::TotalDiff, "Total diff"},
    };
    const auto selected_sort = std::find_if(sort_options.begin(), sort_options.end(),
                                            [this](const auto &option)
                                            { return option.first == collection_sort; });
    const auto *sort_preview = selected_sort != sort_options.end() ? selected_sort->second : "Insta buy";
    if (ImGui::BeginCombo("##CollectionsSort", sort_preview))
    {
        for (const auto &[sort, label] : sort_options)
        {
            const auto selected = collection_sort == sort;
            if (ImGui::Selectable(label, selected))
                collection_sort = sort;
            if (selected)
                ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(100.0f);
    const char *direction_labels[] = {"Ascending", "Descending"};
    auto direction_index = collections_sort_ascending ? 0 : 1;
    if (ImGui::Combo("##CollectionsSortDirection", &direction_index, direction_labels, IM_ARRAYSIZE(direction_labels)))
        collections_sort_ascending = direction_index == 0;

    ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "All open weapon collections  Order: %s | Insta: %s | Diff: %s",
                       coins_str(grand_total_buy_order).c_str(), coins_str(grand_total_instant_buy).c_str(),
                       signed_coins_str(grand_total_diff).c_str());
    ImGui::Separator();

    ImGui::BeginChild("CollectionsContent");

    if (render_section_header("Weapons (" + std::to_string(not_done.size()) + " open)###Weapons", WEAPONS_SECTION_COLOR, ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::Indent();

        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.5f, 1.0f), "Locked (%zu)", priced.size());
        ImGui::Separator();

        for (const auto &entry : priced)
            render_locked_collection(entry, true);

        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f), "Locked - No Price Data (%zu)", no_price.size());
        ImGui::Separator();

        for (const auto &entry : no_price)
            render_locked_collection(entry, true);

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        ImGui::SetNextItemOpen(false, ImGuiCond_Once);
        if (ImGui::CollapsingHeader((std::string("Unlocked (") + std::to_string(done.size()) + ")").c_str()))
        {
            for (const auto *collection : done)
                ImGui::BulletText("%s", collection->first.c_str());
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::SetNextItemOpen(false, ImGuiCond_Once);
        if (ImGui::CollapsingHeader((std::string("Skipped (") + std::to_string(skipped.size()) + ")").c_str()))
        {
            for (const auto *collection : skipped)
            {
                ImGui::BulletText("%s", collection->first.c_str());
                ImGui::SameLine();
                if (ImGui::SmallButton(("Restore##" + collection->first).c_str()))
                {
                    Settings::SkippedCollections.erase(collection->first);
                    Settings::Save(Globals::SettingsPath);
                }
            }
        }

        ImGui::Unindent();
    }

    ImGui::Dummy(ImVec2(0.0f, 12.0f));
    render_minis();

    if (copied_name_popup_requested)
    {
        ImGui::OpenPopup("NameCopiedPopup");
        copied_name_popup_requested = false;
    }

    if (ImGui::BeginPopup("NameCopiedPopup", ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::TextUnformatted("Name copied");
        if (std::chrono::steady_clock::now() >= copied_name_until)
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    ImGui::EndChild();
}

void Render::delivery_child()
{
    if (!delivery_requested)
    {
        if (Settings::APIKey.empty())
        {
            ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "Set an API key in the Settings tab to check the delivery box.");
            return;
        }
        const auto url = L"https://api.guildwars2.com/v2/commerce/delivery?access_token=" +
                         std::wstring(Settings::APIKey.begin(), Settings::APIKey.end());
        delivery_future = HTTPClient::GetRequestAsync(url);
        delivery_requested = true;
        delivery_loaded = false;
        delivery_error.clear();
        delivery_names_requested = false;
        delivery_names_loaded = false;
    }

    if (delivery_future.has_value() &&
        delivery_future->wait_for(std::chrono::seconds(0)) == std::future_status::ready)
    {
        try
        {
            const auto j = json::parse(delivery_future->get());
            if (j.is_object() && j.contains("items"))
            {
                delivery_coins = j.value("coins", 0LL);
                delivery_items.clear();
                for (const auto &item : j["items"])
                    delivery_items.emplace_back(item.value("id", 0), item.value("count", 0));
            }
            else if (j.contains("text"))
                delivery_error = j["text"].get<std::string>();
            else
                delivery_error = "Unexpected response from GW2 API.";
        }
        catch (const std::exception &e)
        {
            delivery_error = std::string("Failed to parse response: ") + e.what();
        }
        delivery_future.reset();
        delivery_loaded = true;
    }

    /* resolve item names for everything currently sitting in the delivery box */
    if (delivery_loaded && delivery_error.empty() && !delivery_names_requested)
    {
        delivery_name_futures.clear();

        std::vector<int> ids;
        for (const auto &[id, count] : delivery_items)
            if (delivery_item_names.find(id) == delivery_item_names.end())
                ids.push_back(id);

        constexpr size_t batch_size = 200;
        for (size_t start = 0; start < ids.size(); start += batch_size)
        {
            std::string id_param;
            for (size_t i = start; i < ids.size() && i < start + batch_size; ++i)
            {
                if (!id_param.empty())
                    id_param += ",";
                id_param += std::to_string(ids[i]);
            }
            const auto url = L"https://api.guildwars2.com/v2/items?ids=" +
                             std::wstring(id_param.begin(), id_param.end());
            delivery_name_futures.push_back(HTTPClient::GetRequestAsync(url));
        }

        delivery_names_requested = true;
        delivery_names_loaded = delivery_name_futures.empty();
    }

    if (delivery_names_requested && !delivery_names_loaded)
    {
        const auto all_ready = std::all_of(delivery_name_futures.begin(), delivery_name_futures.end(),
                                           [](std::future<std::string> &f)
                                           { return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
        if (all_ready)
        {
            for (auto &f : delivery_name_futures)
            {
                try
                {
                    const auto j = json::parse(f.get());
                    if (!j.is_array())
                        continue;
                    for (const auto &entry : j)
                        delivery_item_names[entry.value("id", 0)] = entry.value("name", std::string{});
                }
                catch (const std::exception &)
                {
                    /* skip a malformed batch; those items just fall back to their id */
                }
            }
            delivery_name_futures.clear();
            delivery_names_loaded = true;
        }
    }

    if (ImGui::Button("Refresh Delivery Box"))
    {
        delivery_requested = false;
        delivery_names_requested = false;
        delivery_names_loaded = false;
    }

    ImGui::SameLine();
    if (!delivery_loaded)
        ImGui::TextUnformatted("Loading...");
    else if (!delivery_error.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.0f, 0.0f, 1.0f), "%s", delivery_error.c_str());

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (!delivery_loaded || !delivery_error.empty())
        return;

    const auto coins = copper_to_price(static_cast<int>(delivery_coins));
    ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "Coins to collect: %dg %ds %dc",
                       coins.gold, coins.silver, coins.copper);

    ImGui::Spacing();

    const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg;
    if (!ImGui::BeginTable("DeliveryItemsTable", 2, flags))
        return;

    ImGui::TableSetupColumn("Item", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Count", ImGuiTableColumnFlags_WidthFixed, 80.0f);
    ImGui::TableHeadersRow();

    if (delivery_items.empty())
    {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted("No items to pick up.");
    }

    for (const auto &[id, count] : delivery_items)
    {
        const auto name_it = delivery_item_names.find(id);
        const auto name = name_it != delivery_item_names.end() && !name_it->second.empty()
                              ? name_it->second
                              : std::string("Item #") + std::to_string(id);

        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(name.c_str());
        ImGui::TableNextColumn();
        ImGui::Text("%d", count);
    }

    ImGui::EndTable();
}

void Render::watchlist_child()
{
    static char item_id_input[16] = {};
    static char item_name_input[64] = {};

    ImGui::TextUnformatted("Add Item ID");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120.0f);
    const auto id_submitted = ImGui::InputText("##WatchlistItemId", item_id_input, sizeof(item_id_input), ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    ImGui::TextUnformatted("Name");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(160.0f);
    const auto name_submitted = ImGui::InputText("##WatchlistItemName", item_name_input, sizeof(item_name_input), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if (ImGui::Button("Add##Watchlist") || id_submitted || name_submitted)
    {
        const auto item_id = std::atoi(item_id_input);
        auto &custom_items = Settings::CustomItems;
        const auto already_tracked = std::find_if(custom_items.begin(), custom_items.end(), [item_id](const auto &custom_item)
                                                  { return custom_item.item_id == item_id; });
        if (item_id > 0 && already_tracked == custom_items.end())
        {
            custom_items.push_back(CustomItem{item_id, item_name_input});
            Settings::WatchlistPriceAlerts.push_back(WatchlistPriceAlert{.item_id = item_id});
            Settings::Save(Globals::SettingsPath);
            data.requested = false;
        }
        item_id_input[0] = '\0';
        item_name_input[0] = '\0';
    }

    ImGui::Spacing();

    if (Settings::CustomItems.empty())
    {
        ImGui::TextUnformatted("No custom item IDs added yet. GW2 TP prices (buy/sell/flip) will show here.");
        return;
    }

    const auto window_width = ImGui::GetWindowContentRegionWidth();
    const auto large_window = window_width > 450.0F;
    const auto very_large_window = window_width > 750.0F;
    const auto child_size = ImVec2(window_width * (very_large_window ? 0.33f : (large_window ? 0.5f : 1.0F)), TABLE_HEIGHT_PX + 90.0f);

    auto settings_changed = false;
    for (const auto &custom_item : Settings::CustomItems)
    {
        const auto alert = std::find_if(Settings::WatchlistPriceAlerts.begin(), Settings::WatchlistPriceAlerts.end(), [&](const auto &candidate)
                                        { return candidate.item_id == custom_item.item_id; });
        if (alert == Settings::WatchlistPriceAlerts.end())
        {
            Settings::WatchlistPriceAlerts.push_back(WatchlistPriceAlert{.item_id = custom_item.item_id});
            settings_changed = true;
        }
    }

    auto remove_id = -1;
    auto idx = 0U;
    for (const auto &custom_item : Settings::CustomItems)
    {
        const auto item_id = custom_item.item_id;
        const auto display_name = custom_item.name.empty() ? std::to_string(item_id) : custom_item.name;
        ImGui::BeginChild(("watchlistChild" + std::to_string(idx)).c_str(), child_size, false, ImGuiWindowFlags_AlwaysAutoResize);

        if (ImGui::SmallButton(("Remove##" + std::to_string(item_id)).c_str()))
            remove_id = item_id;

        auto &alert = *std::find_if(Settings::WatchlistPriceAlerts.begin(), Settings::WatchlistPriceAlerts.end(), [item_id](const auto &candidate)
                                    { return candidate.item_id == item_id; });
        ImGui::SameLine();
        ImGui::TextDisabled("Price alerts (0 disables)");
        if (render_price_threshold_input("Buy >=", "BuyAlert", alert.buy_threshold))
        {
            alert.buy_crossed = false;
            watchlist_alerts_evaluated_for_load = false;
            settings_changed = true;
        }
        if (render_price_threshold_input("Sell <=", "SellAlert", alert.sell_threshold))
        {
            alert.sell_crossed = false;
            watchlist_alerts_evaluated_for_load = false;
            settings_changed = true;
        }

        render_custom_item_table("custom_" + std::to_string(item_id), display_name);

        ImGui::EndChild();
        if (very_large_window && (idx % 3 != 2))
            ImGui::SameLine();
        else if (!very_large_window && large_window && (idx % 2 == 0))
            ImGui::SameLine();
        ++idx;
    }

    if (remove_id != -1)
    {
        auto &custom_items = Settings::CustomItems;
        custom_items.erase(std::remove_if(custom_items.begin(), custom_items.end(), [remove_id](const auto &custom_item)
                                          { return custom_item.item_id == remove_id; }),
                           custom_items.end());
        Settings::WatchlistPriceAlerts.erase(
            std::remove_if(Settings::WatchlistPriceAlerts.begin(), Settings::WatchlistPriceAlerts.end(), [remove_id](const auto &alert)
                           { return alert.item_id == remove_id; }),
            Settings::WatchlistPriceAlerts.end());
        watchlist_price_alert_notifications.erase(
            std::remove_if(watchlist_price_alert_notifications.begin(), watchlist_price_alert_notifications.end(), [remove_id](const auto &notification)
                           { return notification.item_id == remove_id; }),
            watchlist_price_alert_notifications.end());
        pending_watchlist_price_alert_notifications.erase(
            std::remove_if(pending_watchlist_price_alert_notifications.begin(), pending_watchlist_price_alert_notifications.end(), [remove_id](const auto &notification)
                           { return notification.item_id == remove_id; }),
            pending_watchlist_price_alert_notifications.end());
        data.api_data.erase("custom_" + std::to_string(remove_id));
        settings_changed = true;
    }

    if (settings_changed)
        Settings::Save(Globals::SettingsPath);
}

void Render::update_watchlist_price_alerts()
{
    if (!data.loaded)
    {
        watchlist_alerts_evaluated_for_load = false;
        return;
    }

    if (watchlist_alerts_evaluated_for_load)
        return;

    watchlist_alerts_evaluated_for_load = true;
    const auto now = std::chrono::steady_clock::now();
    auto settings_changed = false;

    for (auto &alert : Settings::WatchlistPriceAlerts)
    {
        const auto custom_item = std::find_if(Settings::CustomItems.begin(), Settings::CustomItems.end(), [&](const auto &item)
                                              { return item.item_id == alert.item_id; });
        const auto prices = data.api_data.find("custom_" + std::to_string(alert.item_id));
        if (custom_item == Settings::CustomItems.end() || prices == data.api_data.end())
            continue;

        const auto item_name = custom_item->name.empty() ? "Item #" + std::to_string(alert.item_id) : custom_item->name;
        const auto evaluate = [&](const std::optional<int> current_price, const int threshold, bool &was_crossed, const bool is_buy_alert)
        {
            if (!current_price.has_value() || *current_price <= 0)
                return;

            const auto crossed = threshold > 0 && (is_buy_alert ? *current_price >= threshold : *current_price <= threshold);
            /* only once, until the threshold is changed */
            if (crossed && !was_crossed)
            {
                was_crossed = true;
                settings_changed = true;
                pending_watchlist_price_alert_notifications.push_back(PriceAlertNotification{
                    .item_id = alert.item_id,
                    .item_name = item_name,
                    .current_price = *current_price,
                    .threshold = threshold,
                    .is_buy_alert = is_buy_alert,
                    .created_at = now,
                });
            }
        };

        evaluate(get_api_int_value(prices->second, "buy"), alert.buy_threshold, alert.buy_crossed, true);
        evaluate(get_api_int_value(prices->second, "sell"), alert.sell_threshold, alert.sell_crossed, false);
    }

    if (settings_changed)
        Settings::Save(Globals::SettingsPath);
}

void Render::update_outdated_order_notifications()
{
    if (!Settings::ShowOutdatedOrders)
        return;

    static constexpr auto POLL_INTERVAL = std::chrono::seconds(60);
    static constexpr std::size_t MAX_REMEMBERED_ORDERS = 1000;

    const auto now = std::chrono::steady_clock::now();

    if (!my_orders_polling_started || (now - last_my_orders_poll_time) >= POLL_INTERVAL)
    {
        /* force a fresh poll, but only every POLL_INTERVAL so we don't clobber the tab's request each frame */
        data.my_orders_requested = false;
        data.request_my_orders();
        last_my_orders_poll_time = now;
        my_orders_polling_started = true;
    }

    data.store_my_orders();

    /* a failed poll says nothing about the orders */
    if (!data.my_orders_loaded || !data.my_orders_error.empty())
        return;

    auto settings_changed = false;
    const auto add_new_notifications = [&](const std::vector<MyOrderEntry> &outdated, const std::vector<MyOrderEntry> &leading, const bool is_buy)
    {
        for (const auto &order : outdated)
        {
            if (Settings::NotifiedOutdatedOrderIds.contains(order.order_id))
                continue;

            /* one popup per item, no matter how many orders it has or how often they get outdated */
            const auto announced = [&](const MyOrderEntry &other)
            { return other.item_id == order.item_id && Settings::NotifiedOutdatedOrderIds.contains(other.order_id); };
            const auto item_announced = std::ranges::any_of(outdated, announced) || std::ranges::any_of(leading, announced);

            /* persisted so a restart won't re-trigger a popup already shown for this order */
            Settings::NotifiedOutdatedOrderIds.insert(order.order_id);
            settings_changed = true;

            /* don't spam notifications for orders that were already outdated when the addon started */
            if (item_announced || !outdated_order_baseline_initialized)
                continue;

            pending_outdated_order_notifications.push_back(OutdatedOrderNotification{
                .item_id = order.item_id,
                .item_name = order.item_name,
                .my_price = order.my_price,
                .curr_price = order.curr_price,
                .is_buy = is_buy,
                .created_at = now,
            });
        }
    };

    add_new_notifications(data.my_orders_buys, data.my_orders_buys_current, true);
    add_new_notifications(data.my_orders_sells, data.my_orders_sells_current, false);
    outdated_order_baseline_initialized = true;

    if (!settings_changed)
        return;

    /* an order can be missing in a single response, so only forget the gone ones when the list gets long */
    if (Settings::NotifiedOutdatedOrderIds.size() > MAX_REMEMBERED_ORDERS)
    {
        std::set<long long> current_ids;
        for (const auto *orders : {&data.my_orders_buys, &data.my_orders_sells, &data.my_orders_buys_current, &data.my_orders_sells_current})
            for (const auto &order : *orders)
                current_ids.insert(order.order_id);
        std::erase_if(Settings::NotifiedOutdatedOrderIds, [&](const long long order_id)
                      { return !current_ids.contains(order_id); });
    }
    Settings::Save(Globals::SettingsPath);
}

Texture *Render::get_item_icon_texture(int item_id)
{
    auto &state = item_icon_states[item_id];

    if (state.identifier.empty())
        state.identifier = "GW2HB_ITEM_ICON_" + std::to_string(item_id);

    const auto cache_path = Globals::AddonPath / "item_icons" / (std::to_string(item_id) + ".png");

    if (!state.icon_url_requested)
    {
        if (std::filesystem::exists(cache_path))
        {
            /* reuse the icon already downloaded on a previous session instead of hitting the network again */
            Globals::APIDefs->LoadTextureFromFile(state.identifier.c_str(), cache_path.string().c_str(), nullptr);
            state.icon_url_requested = true;
            state.image_requested = true;
            state.texture_load_requested = true;
        }
        else
        {
            const auto wstr_url = L"https://api.guildwars2.com/v2/items/" + std::to_wstring(item_id);
            state.icon_info_future = HTTPClient::GetRequestAsync(wstr_url);
            state.icon_url_requested = true;
        }
    }
    else if (state.icon_info_future.has_value())
    {
        if (state.icon_info_future->wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            try
            {
                const auto response = state.icon_info_future->get();
                const auto j = json::parse(response);
                const auto icon_url = j.value("icon", std::string{});
                if (!icon_url.empty())
                    state.image_future = HTTPClient::GetRequestAsync(std::wstring(icon_url.begin(), icon_url.end()));
            }
            catch (const std::exception &)
            {
                /* no icon available for this item; keep showing the popup without an image */
            }
            state.icon_info_future.reset();
            state.image_requested = true;
        }
    }
    else if (state.image_requested && state.image_future.has_value())
    {
        if (state.image_future->wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            const auto image_bytes = state.image_future->get();
            if (!image_bytes.empty())
            {
                try
                {
                    std::filesystem::create_directories(cache_path.parent_path());
                    std::ofstream file(cache_path, std::ios::binary);
                    file.write(image_bytes.data(), static_cast<std::streamsize>(image_bytes.size()));
                }
                catch (const std::filesystem::filesystem_error &)
                {
                    /* caching is best-effort; texture can still be loaded from memory below */
                }

                Globals::APIDefs->LoadTextureFromMemory(state.identifier.c_str(), (void *)image_bytes.data(), image_bytes.size(), nullptr);
            }

            state.image_future.reset();
            state.texture_load_requested = true;
        }
    }

    return Globals::APIDefs->GetTexture(state.identifier.c_str());
}

float Render::render_squad_note_notifications()
{
    static constexpr auto NOTIFICATION_SECONDS = 3.0f;
    static constexpr auto NOTIFICATION_WIDTH = 260.0f;
    static constexpr auto NOTIFICATION_MAX_HEIGHT = 320.0f;
    static constexpr auto NOTIFICATION_SPACING = 8.0f;

    const auto offset_y = 10.0f;
    std::ranges::move(SquadNotes::TakeNotedJoins(), std::back_inserter(squad_note_notifications));
    if (squad_note_notifications.empty())
        return offset_y;

    /* one at a time; combat only holds back the next one, so each is shown once and for its full time */
    auto &notification = squad_note_notifications.front();
    if (notification.shown_seconds == 0.0f && Settings::HideNotificationsInCombat && Globals::IsInCombat())
        return offset_y;

    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                       ImGuiWindowFlags_AlwaysAutoResize;

    ImGui::SetNextWindowPos(ImVec2(10.0f, offset_y), ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints(ImVec2(NOTIFICATION_WIDTH, 0.0f), ImVec2(NOTIFICATION_WIDTH, NOTIFICATION_MAX_HEIGHT));
    ImGui::SetNextWindowBgAlpha(0.9f);

    auto dismissed = false;
    if (ImGui::Begin(("##SquadNoteJoin" + notification.account_name).c_str(), nullptr, flags))
    {
        if (ImGui::IsWindowAppearing())
            ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());

        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(ImVec4(0.5f, 0.8f, 1.0f, 1.0f), "%s joined", notification.account_name.c_str());
        if (!notification.character_name.empty())
            ImGui::TextDisabled("%s", notification.character_name.c_str());
        ImGui::TextDisabled("You have seen them %dx", notification.times_seen);
        ImGui::Separator();
        if (!notification.note.empty())
        {
            ImGui::TextColored(ImVec4(0.5f, 0.8f, 1.0f, 1.0f), "Your note");
            ImGui::TextUnformatted(notification.note.c_str());
        }
        render_friend_notes(notification.friend_notes);
        ImGui::TextDisabled("(click to dismiss)");
        ImGui::PopTextWrapPos();

        if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            dismissed = true;
    }
    const auto window_height = ImGui::GetWindowSize().y;
    ImGui::End();

    /* counts drawn time only, because nothing is drawn in loading screens or while the map is open */
    notification.shown_seconds += (std::min)(ImGui::GetIO().DeltaTime, 0.1f);
    if (dismissed || notification.shown_seconds >= NOTIFICATION_SECONDS)
        squad_note_notifications.erase(squad_note_notifications.begin());

    return offset_y + window_height + NOTIFICATION_SPACING;
}

void Render::render_outdated_order_notifications(float offset_y)
{
    if (!Settings::ShowOutdatedOrders)
        return;

    const auto in_combat = Settings::HideNotificationsInCombat && Globals::IsInCombat();

    if (!in_combat && !pending_outdated_order_notifications.empty())
    {
        const auto now = std::chrono::steady_clock::now();
        for (auto &pending : pending_outdated_order_notifications)
        {
            pending.created_at = now;
            outdated_order_notifications.push_back(std::move(pending));
        }
        pending_outdated_order_notifications.clear();
    }

    /* visible ones count as shown, so they don't come back after the fight */
    if (in_combat)
        outdated_order_notifications.clear();
    if (outdated_order_notifications.empty())
        return;

    static constexpr auto NOTIFICATION_DURATION = std::chrono::seconds(10);
    static constexpr auto NOTIFICATION_WIDTH = 260.0f;
    static constexpr auto NOTIFICATION_SPACING = 8.0f;

    const auto now = std::chrono::steady_clock::now();

    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                       ImGuiWindowFlags_AlwaysAutoResize;

    auto it = outdated_order_notifications.begin();
    while (it != outdated_order_notifications.end())
    {
        if ((now - it->created_at) >= NOTIFICATION_DURATION)
        {
            it = outdated_order_notifications.erase(it);
            continue;
        }

        const auto my_price = copper_to_price(it->my_price);
        const auto curr_price = copper_to_price(it->curr_price);
        const auto window_id = "##OutdatedOrder" + std::to_string(it->item_id) + (it->is_buy ? "Buy" : "Sell");

        ImGui::SetNextWindowPos(ImVec2(10.0f, offset_y), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(NOTIFICATION_WIDTH, 0.0f), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.9f);

        auto dismissed = false;

        if (ImGui::Begin(window_id.c_str(), nullptr, flags))
        {
            ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.2f, 1.0f), "Outdated %s Order", it->is_buy ? "Buy" : "Sell");
            ImGui::Separator();

            const auto *icon_texture = get_item_icon_texture(it->item_id);
            if (icon_texture != nullptr && icon_texture->Resource != nullptr)
            {
                ImGui::Image((ImTextureID)icon_texture->Resource, ImVec2(32.0f, 32.0f));
                ImGui::SameLine();
            }

            ImGui::BeginGroup();
            ImGui::TextUnformatted(it->item_name.c_str());
            ImGui::Text("My Price: %dg %ds %dc", my_price.gold, my_price.silver, my_price.copper);
            ImGui::Text("Curr Price: %dg %ds %dc", curr_price.gold, curr_price.silver, curr_price.copper);
            ImGui::EndGroup();
            ImGui::TextDisabled("(click to dismiss)");

            if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                dismissed = true;
        }
        const auto window_height = ImGui::GetWindowSize().y;
        ImGui::End();

        if (dismissed)
        {
            it = outdated_order_notifications.erase(it);
            continue;
        }

        offset_y += window_height + NOTIFICATION_SPACING;
        ++it;
    }
}

void Render::render_watchlist_price_alert_notifications()
{
    const auto in_combat = Settings::HideNotificationsInCombat && Globals::IsInCombat();

    if (!in_combat && !pending_watchlist_price_alert_notifications.empty())
    {
        const auto now = std::chrono::steady_clock::now();
        for (auto &pending : pending_watchlist_price_alert_notifications)
        {
            pending.created_at = now;
            watchlist_price_alert_notifications.push_back(std::move(pending));
        }
        pending_watchlist_price_alert_notifications.clear();
    }

    /* visible ones count as shown, so they don't come back after the fight */
    if (in_combat)
        watchlist_price_alert_notifications.clear();
    if (watchlist_price_alert_notifications.empty())
        return;

    static constexpr auto NOTIFICATION_DURATION = std::chrono::seconds(10);
    static constexpr auto NOTIFICATION_WIDTH = 280.0f;
    static constexpr auto NOTIFICATION_SPACING = 8.0f;

    const auto now = std::chrono::steady_clock::now();
    auto offset_y = 10.0f;

    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                       ImGuiWindowFlags_AlwaysAutoResize;

    auto it = watchlist_price_alert_notifications.begin();
    while (it != watchlist_price_alert_notifications.end())
    {
        if ((now - it->created_at) >= NOTIFICATION_DURATION)
        {
            it = watchlist_price_alert_notifications.erase(it);
            continue;
        }

        const auto current_price = copper_to_price(it->current_price);
        const auto threshold = copper_to_price(it->threshold);
        const auto window_id = "##PriceAlert" + std::to_string(it->item_id) + (it->is_buy_alert ? "Buy" : "Sell");
        const auto x = (std::max)(10.0f, ImGui::GetIO().DisplaySize.x - NOTIFICATION_WIDTH - 10.0f);

        ImGui::SetNextWindowPos(ImVec2(x, offset_y), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(NOTIFICATION_WIDTH, 0.0f), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.9f);

        auto dismissed = false;
        if (ImGui::Begin(window_id.c_str(), nullptr, flags))
        {
            ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "%s Price Alert", it->is_buy_alert ? "Buy" : "Sell");
            ImGui::Separator();

            const auto *icon_texture = get_item_icon_texture(it->item_id);
            if (icon_texture != nullptr && icon_texture->Resource != nullptr)
            {
                ImGui::Image((ImTextureID)icon_texture->Resource, ImVec2(32.0f, 32.0f));
                ImGui::SameLine();
            }

            ImGui::BeginGroup();
            ImGui::TextUnformatted(it->item_name.c_str());
            ImGui::Text("Current: %dg %ds %dc", current_price.gold, current_price.silver, current_price.copper);
            ImGui::Text("Threshold: %dg %ds %dc", threshold.gold, threshold.silver, threshold.copper);
            ImGui::EndGroup();
            ImGui::TextDisabled("(click to dismiss)");

            if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                dismissed = true;
        }
        const auto window_height = ImGui::GetWindowSize().y;
        ImGui::End();

        if (dismissed)
        {
            it = watchlist_price_alert_notifications.erase(it);
            continue;
        }

        offset_y += window_height + NOTIFICATION_SPACING;
        ++it;
    }
}

void Render::calculators_child()
{
    const auto window_width = ImGui::GetWindowContentRegionWidth();

    ImGui::BeginChild("CalculatorsContent", ImVec2(window_width, -1.0), false, ImGuiWindowFlags_AlwaysAutoResize);

    const auto available_width = ImGui::GetContentRegionAvail().x;
    const auto item_spacing = ImGui::GetStyle().ItemSpacing.x;
    const auto side_by_side = available_width >= 688.0f;
    const auto child_width = side_by_side ? (available_width - item_spacing) * 0.5f : available_width;

    ImGui::BeginChild("ProfitCalculator", ImVec2(child_width, 170.0f), false);
    RenderUI::render_profit_calculator();
    ImGui::EndChild();

    if (side_by_side)
        ImGui::SameLine();

    ImGui::BeginChild("GemExchangeCalculator", ImVec2(child_width, 170.0f), false);
    RenderUI::render_gem_gold_calculator();
    ImGui::EndChild();

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    RenderUI::render_krait_materials_calculator();

    ImGui::EndChild();
}

void Render::settings_child()
{
    static char api_key[256] = {};
    static bool initialized = false;
    if (!initialized)
    {
        strncpy_s(api_key, Settings::APIKey.c_str(), _TRUNCATE);
        initialized = true;
    }

    ImGui::TextUnformatted("API Key");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(300.0f);
    ImGui::InputText("##APIKey", api_key, sizeof(api_key));
    ImGui::SameLine();

    if (ImGui::Button("Save API Key"))
    {
        Settings::APIKey = api_key;
        Settings::Save(Globals::SettingsPath);
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::TextUnformatted("Secondary API Keys (used only for the Completions tab)");

    static char secondary_label[64] = {};
    static char secondary_key[256] = {};
    ImGui::TextUnformatted("Label");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120.0f);
    ImGui::InputText("##SecondaryLabel", secondary_label, sizeof(secondary_label));
    ImGui::SameLine();
    ImGui::TextUnformatted("Key");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(260.0f);
    ImGui::InputText("##SecondaryKey", secondary_key, sizeof(secondary_key));
    ImGui::SameLine();
    if (ImGui::Button("Add##SecondaryKey"))
    {
        if (secondary_key[0] != '\0')
        {
            const auto label = secondary_label[0] != '\0'
                                   ? std::string(secondary_label)
                                   : "Account " + std::to_string(Settings::SecondaryAPIKeys.size() + 1);
            Settings::SecondaryAPIKeys.push_back(SecondaryAccount{label, secondary_key});
            Settings::Save(Globals::SettingsPath);
            secondary_label[0] = '\0';
            secondary_key[0] = '\0';
        }
    }

    auto remove_secondary = -1;
    for (auto i = 0; i < static_cast<int>(Settings::SecondaryAPIKeys.size()); ++i)
    {
        const auto &account = Settings::SecondaryAPIKeys[i];
        ImGui::BulletText("%s", account.name.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton(("Remove##Secondary" + std::to_string(i)).c_str()))
            remove_secondary = i;
    }

    if (remove_secondary != -1)
    {
        Settings::SecondaryAPIKeys.erase(Settings::SecondaryAPIKeys.begin() + remove_secondary);
        Settings::Save(Globals::SettingsPath);
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (ImGui::Button("Open Settings Folder"))
    {
        const auto settings_folder = Globals::SettingsPath.parent_path().string();
        ShellExecuteA(nullptr, "open", settings_folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    ImGui::Spacing();
    if (ImGui::Button("Update Scripts"))
        ImGui::OpenPopup("Confirm Script Update");

    if (ImGui::BeginPopupModal("Confirm Script Update", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::TextUnformatted("Download the latest scripts?");
        if (ImGui::Button("OK"))
        {
            RenderUI::update_scripts(Globals::AddonPath);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel"))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (ImGui::Checkbox("Launch Scripts in Background", &Settings::ScriptsInBackground))
        Settings::Save(Globals::SettingsPath);

    if (ImGui::Checkbox("Show Outdated Orders Popup", &Settings::ShowOutdatedOrders))
        Settings::Save(Globals::SettingsPath);

    if (ImGui::Checkbox("Hide Notifications While In Combat", &Settings::HideNotificationsInCombat))
        Settings::Save(Globals::SettingsPath);

    if (ImGui::Checkbox("Show Silver in Collection Prices", &Settings::ShowCollectionPriceSilver))
        Settings::Save(Globals::SettingsPath);

    if (ImGui::Checkbox("Show Copper in Collection Prices", &Settings::ShowCollectionPriceCopper))
        Settings::Save(Globals::SettingsPath);

    if (ImGui::Checkbox("Show Only Bosses of Raids in Completions", &Settings::RaidBossesOnly))
        Settings::Save(Globals::SettingsPath);

    if (ImGui::Checkbox("Show Dungeons in Completions", &Settings::ShowDungeons))
        Settings::Save(Globals::SettingsPath);

    if (ImGui::Checkbox("Show World Bosses in Completions", &Settings::ShowWorldBosses))
        Settings::Save(Globals::SettingsPath);

    ImGui::TextUnformatted("Ecto rate for salvaging");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(100.0f);
    if (ImGui::InputFloat("##EctoRate", &Settings::EctoRate, 0.01f, 1.0f, "%.2f"))
    {
        Settings::EctoRate = std::clamp(Settings::EctoRate, 0.0f, 1.0f);
        Settings::Save(Globals::SettingsPath);
    }
}

void Render::render()
{
    update_outdated_order_notifications();
    update_watchlist_price_alerts();
    render_outdated_order_notifications(render_squad_note_notifications());
    render_watchlist_price_alert_notifications();
    apply_picked_squad_notes_path();
    update_squad_notes_sync();
    update_skill_casts();

    if (!show_window)
        return;

    if (ImGui::Begin("GW2 HelperBox++", &show_window))
    {
        /* ImGui would keep the mouse wheel on the list it started in for 2 seconds, even when another one is under the mouse by now */
        auto &wheeling_window = ImGui::GetCurrentContext()->WheelingWindow;
        if (wheeling_window != nullptr && wheeling_window->RootWindow == ImGui::GetCurrentWindow())
            wheeling_window = nullptr;

        if (ImGui::BeginTabBar("GW2HBTabs"))
        {
            if (ImGui::BeginTabItem("Prices"))
            {
                top_section_child();
                table_child();
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Orders"))
            {
                delivery_child();
                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();
                my_orders_child();
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Calculators"))
            {
                calculators_child();
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Collections"))
            {
                collections_child();
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Completions"))
            {
                weekly_child();
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Characters"))
            {
                characters_child();
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Squad Notes"))
            {
                squad_notes_child();
                ImGui::EndTabItem();
            }

#ifdef GW2HB_DEBUG
            if (ImGui::BeginTabItem("Memory Reader"))
            {
                memory_reader_child();
                ImGui::EndTabItem();
            }
#endif

            if (ImGui::BeginTabItem("Settings"))
            {
                settings_child();
                ImGui::EndTabItem();
            }

            ImGui::EndTabBar();
        }
    }

    ImGui::End();
}
