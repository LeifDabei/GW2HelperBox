#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <future>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "nexus/Nexus.h"

#include "Data.h"
#include "Settings.h"
#include "SquadNotes.h"
#include "Types.h"

class Render
{
public:
    constexpr static auto TABLE_HEIGHT_PX = 150.0F;
    constexpr static auto NAME_COLUMN_WIDTH_PX = 140.0F;
    constexpr static auto NUMBER_COLUMN_WIDTH_PX = 25.0F;
    constexpr static auto OFFSET_PX = 40.0F;

    Data data;
    bool &show_window;

    void render();

    Render(bool &show_window) : show_window(show_window) {}

private:
    enum class PriceFilter
    {
        All,
        Gear,
        Craft,
        Runes,
        Forges,
        Sigils,
        Relics,
    };

    enum class CollectionSort
    {
        InstantBuy,
        BuyOrder,
        ItemsNeeded,
        TotalDiff,
    };

    int render_table(const std::string &request_id);
    void top_section_child();

    void table_child();
    void render_tables_for_commands(const std::set<std::string> &commands, uint32_t &idx);
    void my_orders_child();
    void collections_child();
    void request_minis();
    void store_minis();
    void render_minis();
    void sort_collections(std::vector<LockedCollection> &collections) const;
    void render_locked_collection(const LockedCollection &entry, bool can_skip);
    void delivery_child();
    void calculators_child();
    void settings_child();
    void update_skill_casts();
    void memory_reader_child();
    void weekly_child();
    void characters_child();
    void update_infinite_gathering_tools();
    void render_infinite_gathering_tools();
    void squad_notes_child();
    void render_squad_notes_sharing();
    void render_squad_notes_sync();
    void update_squad_notes_sync();
    void show_own_squad_notes_file();
    void add_blocked_players();
    void apply_picked_squad_notes_path();
    void merge_squad_notes(SharedNotes shared);
    void render_note_input(const std::string &account_name);

    int render_custom_item_table(const std::string &request_id, const std::string &display_name);
    void watchlist_child();

    void update_outdated_order_notifications();
    float render_squad_note_notifications();
    void render_outdated_order_notifications(float offset_y);
    void update_watchlist_price_alerts();
    void render_watchlist_price_alert_notifications();
    Texture *get_item_icon_texture(int item_id);

    std::vector<OutdatedOrderNotification> outdated_order_notifications;
    std::vector<OutdatedOrderNotification> pending_outdated_order_notifications;
    std::map<int, ItemIconState> item_icon_states;
    std::chrono::steady_clock::time_point last_my_orders_poll_time{};
    bool my_orders_polling_started = false;
    bool outdated_order_baseline_initialized = false;
    std::vector<PriceAlertNotification> watchlist_price_alert_notifications;
    std::vector<PriceAlertNotification> pending_watchlist_price_alert_notifications;
    bool watchlist_alerts_evaluated_for_load = false;

    std::optional<std::future<std::string>> account_skins_future;
    std::set<int> unlocked_skins;
    bool account_skins_requested = false;
    bool account_skins_loaded = false;
    std::string account_skins_error;

    std::vector<std::future<std::string>> collection_price_futures;
    std::map<int, std::pair<int, int>> collection_item_prices; // item_id -> {buy_unit, sell_unit} copper
    bool collection_prices_requested = false;
    bool collection_prices_loaded = false;
    CollectionSort collection_sort = CollectionSort::InstantBuy;
    bool collections_sort_ascending = true;

    std::optional<std::future<std::string>> account_minis_future;
    std::optional<std::future<std::string>> minis_def_future;
    static constexpr std::size_t MINI_PRICE_BATCH_SIZE = 200;
    std::vector<std::future<std::string>> mini_price_futures;
    std::optional<std::future<std::string>> mini_collections_future;
    std::vector<MiniEntry> locked_minis;            // everything missing, only filled until the prices arrive
    std::vector<LockedCollection> mini_collections; // the missing minis that can be traded
    std::vector<std::string> account_bound_minis;
    std::vector<std::string> unlocked_minis;
    bool minis_loaded = false;
    bool mini_prices_incomplete = false;
    std::string minis_error;

    PriceFilter price_filter = PriceFilter::All; // active filter for the Prices tab tables

    std::optional<std::future<std::string>> delivery_future;
    long long delivery_coins = 0;
    std::vector<std::pair<int, int>> delivery_items; // {item_id, count} ready to pick up
    bool delivery_requested = false;
    bool delivery_loaded = false;
    std::string delivery_error;

    std::vector<std::future<std::string>> delivery_name_futures;
    std::map<int, std::string> delivery_item_names; // item_id -> name
    bool delivery_names_requested = false;
    bool delivery_names_loaded = false;

    std::optional<std::future<std::string>> raids_def_future;
    std::optional<std::future<std::string>> dungeons_def_future;
    std::optional<std::future<std::string>> account_raids_future;
    std::optional<std::future<std::string>> account_dungeons_future;
    std::optional<std::future<std::string>> worldbosses_def_future;
    std::optional<std::future<std::string>> account_worldbosses_future;
    std::optional<std::future<std::string>> weekly_strikes_future;
    std::optional<std::future<std::string>> wizard_vault_weekly_future;
    bool weekly_requested = false;
    bool weekly_loaded = false;
    std::string weekly_error;
    std::string weekly_strikes_error;
    std::string wizard_vault_weekly_error;
    int completions_account_index = 0; // 0 = main account, 1..N = secondary keys
    std::string loaded_completions_account_key;
    std::string weekly_request_account_key;
    std::string weekly_request_account_name;
    std::vector<std::pair<std::string, std::string>> completions_refresh_queue; // name and API key
    std::set<std::string> failed_completions_accounts;
    std::vector<RaidWing> raid_wings;
    std::vector<std::pair<std::string, std::vector<std::string>>> dungeon_defs; // dungeon id -> path ids
    std::vector<std::string> world_bosses;                                      // all world boss ids
    std::set<std::string> cleared_raid_events;
    std::set<std::string> cleared_strike_events;
    std::set<std::string> cleared_dungeon_paths;
    std::set<std::string> killed_world_bosses;
    std::vector<WizardVaultObjective> wizard_vault_weekly;

    std::optional<std::future<std::string>> characters_future;
    std::vector<CharacterInfo> characters;
    bool characters_requested = false;
    bool characters_loaded = false;
    std::string characters_error;
    int characters_account_index = 0; // 0 = main account, 1..N = secondary keys
    std::string loaded_characters_account_key;
    std::string characters_request_account_key;
    std::string characters_request_account_name;
    std::vector<std::pair<std::string, std::string>> characters_refresh_queue; // name and API key
    std::set<std::string> failed_characters_accounts;
    std::optional<std::future<std::string>> gathering_tools_future;
    std::set<int> requested_gathering_tools;
    std::map<int, std::string> infinite_gathering_tools; // item id and name
    bool gathering_tools_failed = false;
    float characters_table_width = 0.0f; // to show all columns in full, measured in the previous frame

    static constexpr std::size_t NOTE_BUFFER_SIZE = 512;
    std::map<std::string, std::vector<char>> note_buffers; // account name -> editable note text
    bool show_all_account_notes = true;
    int input_generation = 0; // part of the note field IDs, changes whenever their text is replaced
    int unnamed_notes_generation = 0;
    float squad_notes_controls_height = 0.0f; // between and below the tables, measured in the previous frame
    std::string squad_notes_message;
    bool squad_notes_message_is_error = false;
    std::optional<SharedNotes> unnamed_notes; // picked file that does not say whose notes it has
    char unnamed_notes_name[64] = {};
    bool picking_sync_folder = false;                            // whether the open file dialog is for the sync folder or a merge
    std::array<std::string, 3> applied_sync_config;              // folder, name and ID the sync is running with
    std::vector<SquadNoteNotification> squad_note_notifications; // shown one after another
};
