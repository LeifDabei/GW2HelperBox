#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <format>
#include <fstream>
#include <mutex>
#include <random>
#include <set>
#include <utility>

#include "SquadNotes.h"
#include "Shared.h"

namespace
{
    constexpr std::uintmax_t MAX_SHARED_FILE_SIZE = 4 * 1024 * 1024;
    constexpr auto REJOIN_WINDOW = std::chrono::minutes(5);

    std::mutex mutex;
    std::map<std::string, AccountNote> notes;
    std::set<std::string> kept_accounts; // saved once, so their stats stay saved even without a text
    std::map<std::string, SquadMember> squad;
    std::set<std::string> counted_members; // squad members that were already counted and announced
    std::map<std::string, std::chrono::steady_clock::time_point> left_at;
    std::vector<SquadNoteNotification> noted_joins;
    std::vector<SharedNotes> merged_notes;
    std::vector<SharedNotes> synced_notes;
    FriendNotes friend_notes; // derived from merged_notes and synced_notes
    bool notes_dirty = false;
    bool merged_notes_dirty = false;
    bool notes_file_damaged = false; // it still has to be set aside
    bool notes_lost = false;         // and our notes with it

    std::string format_timestamp(const std::time_t timestamp, const char *format = "%Y-%m-%d %H:%M")
    {
        std::tm local{};
        if (localtime_s(&local, &timestamp) != 0)
            return {};

        char buffer[20] = {};
        std::strftime(buffer, sizeof(buffer), format, &local);
        return buffer;
    }

    std::time_t now()
    {
        return std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    }

    bool has_text(const std::string &note)
    {
        return !std::all_of(note.begin(), note.end(), [](unsigned char character)
                            { return std::isspace(character) != 0; });
    }

    void log(const ELogLevel level, const std::string &message)
    {
        if (Globals::APIDefs != nullptr)
            Globals::APIDefs->Log(level, Globals::ADDON_NAME, message.c_str());
    }

    std::filesystem::path merged_notes_path(const std::filesystem::path &path)
    {
        return path.parent_path() / "friend_notes.json";
    }

    /* Exists until lost notes were restored from the shared folder, because that may only work in a later session. */
    std::filesystem::path lost_marker_path(const std::filesystem::path &path)
    {
        return path.parent_path() / "squad_notes.lost";
    }

    /* Written next to the target and swapped in, so nobody ever reads or keeps a half-written file. */
    bool write_json(const std::filesystem::path &path, const json &content)
    {
        auto temporary = path;
        temporary += L".tmp";
        std::ofstream file(temporary, std::ios::binary);
        file << content.dump(1, '\t', false, json::error_handler_t::replace) << '\n';
        file.close();

        std::error_code error;
        if (file)
            std::filesystem::rename(temporary, path, error);
        if (file && !error)
            return true;

        std::filesystem::remove(temporary, error);
        return false;
    }

    /* A plain squad_notes.json does not say who wrote it, so there the name entered on merging decides. */
    bool is_same_person(const SharedNotes &lhs, const SharedNotes &rhs)
    {
        return lhs.id.empty() || rhs.id.empty() ? lhs.name == rhs.name : lhs.id == rhs.id;
    }

    /* caller must hold the mutex */
    bool has_friend_text(const std::string &account_name)
    {
        const auto shared = friend_notes.find(account_name);
        return shared != friend_notes.end() && std::ranges::any_of(shared->second, [](const FriendNote &friend_note)
                                                                   { return has_text(friend_note.entry.note); });
    }

    /* caller must hold the mutex */
    void update_friend_notes()
    {
        auto people = synced_notes;
        for (const auto &merged : merged_notes)
        {
            const auto synced = std::ranges::find_if(people, [&](const SharedNotes &person)
                                                     { return is_same_person(person, merged); });
            if (synced == people.end())
                people.push_back(merged);
            else if (merged.updated > synced->updated)
                *synced = merged;
        }

        friend_notes.clear();
        for (const auto &person : people)
        {
            for (const auto &[account_name, account_note] : person.notes)
            {
                if (has_text(account_note.note) || account_note.times_seen > 0)
                    friend_notes[account_name].push_back(FriendNote{person.name, account_note});
            }
        }
        notes_dirty = true;
    }

    /* The entries worth keeping: those with a note, plus our stats for accounts a friend has a note on.
       caller must hold the mutex */
    std::map<std::string, AccountNote> saved_notes()
    {
        std::map<std::string, AccountNote> saved;
        for (const auto &[account_name, account_note] : notes)
        {
            if (has_text(account_note.note) || has_friend_text(account_name))
                kept_accounts.insert(account_name);
            if (kept_accounts.contains(account_name))
                saved.emplace(account_name, account_note);
        }
        return saved;
    }

    /* caller must hold the mutex */
    void touch(const SquadMember &member)
    {
        auto &entry = notes[member.account_name];
        const auto timestamp = format_timestamp(now());

        /* update events fire constantly, so only flag a save when something actually changed */
        const auto character_changed = !member.character_name.empty() && entry.last_character != member.character_name;
        if (entry.last_seen == timestamp && !character_changed)
            return;

        if (character_changed)
            entry.last_character = member.character_name;
        entry.last_seen = timestamp;
        notes_dirty = true;
    }

    /* caller must hold the mutex */
    void count_new_members()
    {
        for (const auto &[account_name, member] : squad)
        {
            if (counted_members.contains(account_name))
                continue;

            counted_members.insert(account_name);
            auto &entry = notes[account_name];
            entry.times_seen += 1;
            notes_dirty = true;
            if (!member.is_self && (has_text(entry.note) || has_friend_text(account_name)))
            {
                const auto shared = friend_notes.find(account_name);
                noted_joins.push_back(SquadNoteNotification{
                    .account_name = account_name,
                    .character_name = member.character_name,
                    .times_seen = entry.times_seen,
                    .note = entry.note,
                    .friend_notes = shared != friend_notes.end() ? shared->second : std::vector<FriendNote>{},
                });
            }
            touch(member);
        }
    }

    /* caller must hold the mutex */
    void remember_leaving(const std::string &account_name)
    {
        if (counted_members.erase(account_name) > 0)
            left_at[account_name] = std::chrono::steady_clock::now();
    }
}

namespace SquadNotes
{
    void Load(const std::filesystem::path &path)
    {
        std::lock_guard<std::mutex> lock(mutex);
        notes_lost = std::filesystem::exists(lost_marker_path(path));
        if (std::filesystem::exists(path))
        {
            try
            {
                std::ifstream file(path);
                notes = json::parse(file).get<std::map<std::string, AccountNote>>();
                for (const auto &[account_name, account_note] : notes)
                    kept_accounts.insert(account_name);
            }
            catch (const std::exception &ex)
            {
                notes_file_damaged = true;
                notes_lost = true;
                log(ELogLevel_WARNING, std::string("squad_notes.json could not be parsed: ") + ex.what());
            }
        }

        if (std::filesystem::exists(merged_notes_path(path)))
        {
            try
            {
                std::ifstream file(merged_notes_path(path));
                merged_notes = json::parse(file).get<std::vector<SharedNotes>>();
            }
            catch (const std::exception &ex)
            {
                log(ELogLevel_WARNING, std::string("friend_notes.json could not be parsed: ") + ex.what());
            }
            update_friend_notes();
        }
    }

    void Save(const std::filesystem::path &path)
    {
        json own;
        std::optional<json> merged;
        auto lost = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            own = saved_notes();
            notes_dirty = false;
            lost = notes_lost;
            if (std::exchange(merged_notes_dirty, false))
                merged = merged_notes;
        }

        std::error_code marker_error;
        if (lost)
            std::ofstream{lost_marker_path(path)};
        else
            std::filesystem::remove(lost_marker_path(path), marker_error);

        if (notes_file_damaged)
        {
            const auto damaged_path = path.parent_path() / ("squad_notes.damaged-" + format_timestamp(now(), "%Y%m%d-%H%M%S") + ".json");
            std::error_code error;
            std::filesystem::rename(path, damaged_path, error);
            notes_file_damaged = error && std::filesystem::exists(path);
        }

        if (notes_file_damaged || !write_json(path, own))
            log(ELogLevel_WARNING, "squad_notes.json could not be written.");
        if (merged.has_value() && !write_json(merged_notes_path(path), *merged))
            log(ELogLevel_WARNING, "friend_notes.json could not be written.");
    }

    void Tick(const std::filesystem::path &path)
    {
        const auto *rtapi = Globals::RTAPIData;
        const auto in_group = rtapi != nullptr && rtapi->GameBuild != 0 &&
                              rtapi->GroupType != RTAPI::EGroupType::None && rtapi->GroupMemberCount > 0;
        if (!in_group)
            ClearSquad();

        auto needs_save = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (in_group)
                count_new_members();
            needs_save = std::exchange(notes_dirty, false);
        }

        if (needs_save && !path.empty())
            Save(path);
    }

    void MemberJoined(const SquadMember &member)
    {
        MemberUpdated(member);
    }

    void MemberUpdated(const SquadMember &member)
    {
        if (member.account_name.empty())
            return;

        std::lock_guard<std::mutex> lock(mutex);
        const auto is_new = squad.insert_or_assign(member.account_name, member).second;
        /* RTAPI announces everybody again after each map change */
        const auto left = left_at.find(member.account_name);
        if (is_new && left != left_at.end() && std::chrono::steady_clock::now() - left->second < REJOIN_WINDOW)
            counted_members.insert(member.account_name);
        if (counted_members.contains(member.account_name))
            touch(member);
    }

    void MemberLeft(const std::string &account_name)
    {
        std::lock_guard<std::mutex> lock(mutex);
        squad.erase(account_name);
        remember_leaving(account_name);
    }

    void ClearSquad()
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto &[account_name, member] : squad)
            remember_leaving(account_name);
        squad.clear();
    }

    std::vector<SquadMember> CurrentSquad()
    {
        std::lock_guard<std::mutex> lock(mutex);

        std::vector<SquadMember> members;
        members.reserve(squad.size());
        for (const auto &entry : squad)
            members.push_back(entry.second);

        std::sort(members.begin(), members.end(), [](const auto &lhs, const auto &rhs)
                  {
                      if (lhs.subgroup != rhs.subgroup)
                          return lhs.subgroup < rhs.subgroup;
                      return lhs.account_name < rhs.account_name; });

        return members;
    }

    std::map<std::string, AccountNote> AllNotes()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return notes;
    }

    std::string GetNote(const std::string &account_name)
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto entry = notes.find(account_name);
        return entry == notes.end() ? std::string{} : entry->second.note;
    }

    void SetNote(const std::string &account_name, const std::string &note)
    {
        if (account_name.empty())
            return;

        std::lock_guard<std::mutex> lock(mutex);
        auto &entry = notes[account_name];
        if (entry.note == note)
            return;

        entry.note = note;
        if (!has_text(note))
            kept_accounts.erase(account_name);
        notes_dirty = true;
    }

    bool AddAccount(const std::string &account_name)
    {
        if (account_name.empty())
            return false;

        std::lock_guard<std::mutex> lock(mutex);
        if (notes.find(account_name) != notes.end())
            return false;

        notes[account_name] = AccountNote{};
        notes_dirty = true;
        return true;
    }

    void RemoveAccount(const std::string &account_name)
    {
        std::lock_guard<std::mutex> lock(mutex);
        kept_accounts.erase(account_name);
        if (notes.erase(account_name) > 0)
            notes_dirty = true;
    }

    SharedNotes OwnNotes(const std::string &id, const std::string &name)
    {
        std::lock_guard<std::mutex> lock(mutex);
        return SharedNotes{.id = id, .name = name, .updated = now(), .notes = saved_notes()};
    }

    void RestoreNotes(const SharedNotes &own)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!std::exchange(notes_lost, false))
            return;

        for (const auto &[account_name, account_note] : own.notes)
        {
            auto &entry = notes[account_name];
            if (!has_text(entry.note))
                entry = account_note;
            kept_accounts.insert(account_name);
        }
        notes_dirty = true;
    }

    bool WriteSharedNotes(const std::filesystem::path &path, const SharedNotes &shared)
    {
        return write_json(path, shared);
    }

    std::optional<SharedNotes> ReadSharedNotes(const std::filesystem::path &path)
    {
        try
        {
            if (std::filesystem::file_size(path) > MAX_SHARED_FILE_SIZE)
                return std::nullopt;

            std::ifstream file(path);
            const auto parsed = json::parse(file);
            if (!parsed.is_object())
                return std::nullopt;
            if (parsed.contains("id") && parsed["id"].is_string())
                return parsed.get<SharedNotes>();

            SharedNotes shared;
            for (const auto &[account_name, entry] : parsed.items())
            {
                if (!account_name.empty() && entry.is_object())
                    shared.notes.emplace(account_name, entry.get<AccountNote>());
            }
            return shared;
        }
        catch (const std::exception &)
        {
            return std::nullopt;
        }
    }

    std::string CreateId()
    {
        std::random_device random;
        return std::format("{:08x}{:08x}", random(), random());
    }

    std::size_t CountTexts(const SharedNotes &shared)
    {
        return std::ranges::count_if(shared.notes, [](const auto &entry)
                                     { return has_text(entry.second.note); });
    }

    bool AddMergedNotes(SharedNotes shared)
    {
        if (shared.updated == 0)
            shared.updated = now();

        std::lock_guard<std::mutex> lock(mutex);
        const auto is_replaced = [&](const SharedNotes &merged)
        { return is_same_person(merged, shared); };
        if (std::ranges::any_of(merged_notes, [&](const SharedNotes &merged)
                                { return is_replaced(merged) && merged.updated > shared.updated; }))
            return false;

        std::erase_if(merged_notes, is_replaced);
        merged_notes.push_back(std::move(shared));
        merged_notes_dirty = true;
        update_friend_notes();
        return true;
    }

    void RemoveMergedNotes(const std::size_t index)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (index >= merged_notes.size())
            return;

        merged_notes.erase(merged_notes.begin() + index);
        merged_notes_dirty = true;
        update_friend_notes();
    }

    std::vector<MergedPerson> MergedPeople()
    {
        std::lock_guard<std::mutex> lock(mutex);
        std::vector<MergedPerson> people;
        for (const auto &merged : merged_notes)
            people.push_back(MergedPerson{merged.name, format_timestamp(merged.updated, "%Y-%m-%d"), CountTexts(merged)});
        return people;
    }

    void SetSyncedNotes(std::vector<SharedNotes> shared_notes)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (synced_notes == shared_notes)
            return;

        synced_notes = std::move(shared_notes);
        update_friend_notes();
    }

    void KeepSyncedNotes()
    {
        std::vector<SharedNotes> kept;
        {
            std::lock_guard<std::mutex> lock(mutex);
            kept = synced_notes;
        }

        for (auto &shared : kept)
        {
            if (!shared.notes.empty())
                AddMergedNotes(std::move(shared));
        }
    }

    FriendNotes AllFriendNotes()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return friend_notes;
    }

    std::vector<SquadNoteNotification> TakeNotedJoins()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return std::exchange(noted_joins, {});
    }
}
