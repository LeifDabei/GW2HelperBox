#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <fstream>
#include <mutex>
#include <ranges>
#include <string_view>
#include <utility>

#include "SquadNotes.h"
#include "Shared.h"

namespace
{
    std::mutex mutex;
    std::map<std::string, AccountNote> notes;
    std::map<std::string, SquadMember> squad;
    std::vector<SquadNoteNotification> noted_joins;
    bool notes_dirty = false;

    std::string now_timestamp(const char *format = "%Y-%m-%d %H:%M")
    {
        const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        std::tm local{};
        if (localtime_s(&local, &now) != 0)
            return {};

        char buffer[20] = {};
        std::strftime(buffer, sizeof(buffer), format, &local);
        return buffer;
    }

    bool is_space(const unsigned char character)
    {
        return std::isspace(character) != 0;
    }

    bool has_text(const std::string &note)
    {
        return !std::ranges::all_of(note, is_space);
    }

    /* Keeps every distinct part once, so merging the same file again changes nothing.
       Same rules as scripts/merge_squad_notes.ps1. */
    std::string merge_note_texts(const std::string &mine, const std::string &theirs)
    {
        constexpr std::string_view separator = " | ";

        std::vector<std::string> parts;
        for (const auto &note : {mine, theirs})
        {
            for (const auto range : std::views::split(note, separator))
            {
                auto part = std::string(range.begin(), range.end());
                part.erase(part.begin(), std::ranges::find_if_not(part, is_space));
                while (!part.empty() && is_space(part.back()))
                    part.pop_back();

                if (!part.empty() && std::ranges::find(parts, part) == parts.end())
                    parts.push_back(std::move(part));
            }
        }

        std::string merged;
        for (const auto &part : parts)
        {
            if (!merged.empty())
                merged += separator;
            merged += part;
        }
        return merged;
    }

    /* caller must hold the mutex */
    void touch(const SquadMember &member)
    {
        auto &entry = notes[member.account_name];
        const auto timestamp = now_timestamp();

        /* update events fire constantly, so only flag a save when something actually changed */
        const auto character_changed = !member.character_name.empty() && entry.last_character != member.character_name;
        if (entry.last_seen == timestamp && !character_changed)
            return;

        if (character_changed)
            entry.last_character = member.character_name;
        entry.last_seen = timestamp;
        notes_dirty = true;
    }
}

namespace SquadNotes
{
    void Load(const std::filesystem::path &path)
    {
        if (!std::filesystem::exists(path))
            return;

        try
        {
            std::ifstream file(path);
            const auto parsed = json::parse(file);
            if (parsed.is_object())
            {
                std::lock_guard<std::mutex> lock(mutex);
                notes = parsed.get<std::map<std::string, AccountNote>>();
            }
        }
        catch (const std::exception &ex)
        {
            if (Globals::APIDefs != nullptr)
                Globals::APIDefs->Log(ELogLevel_WARNING, Globals::ADDON_NAME,
                                      (std::string("squad_notes.json could not be parsed: ") + ex.what()).c_str());
        }
    }

    void Save(const std::filesystem::path &path)
    {
        json out;
        {
            std::lock_guard<std::mutex> lock(mutex);
            std::map<std::string, AccountNote> commented_notes;
            for (const auto &[account_name, account_note] : notes)
            {
                if (has_text(account_note.note))
                    commented_notes.emplace(account_name, account_note);
            }

            out = commented_notes;
            notes_dirty = false;
        }

        try
        {
            std::ofstream file(path);
            file << out.dump(1, '\t') << std::endl;
        }
        catch (const std::exception &ex)
        {
            if (Globals::APIDefs != nullptr)
                Globals::APIDefs->Log(ELogLevel_WARNING, Globals::ADDON_NAME,
                                      (std::string("squad_notes.json could not be written: ") + ex.what()).c_str());
        }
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
            needs_save = std::exchange(notes_dirty, false);
        }

        if (needs_save && !path.empty())
            Save(path);
    }

    void MemberJoined(const SquadMember &member)
    {
        if (member.account_name.empty())
            return;

        std::lock_guard<std::mutex> lock(mutex);
        const auto is_new_to_squad = squad.find(member.account_name) == squad.end();
        squad[member.account_name] = member;
        if (is_new_to_squad)
        {
            auto &entry = notes[member.account_name];
            entry.times_seen += 1;
            notes_dirty = true;
            if (!member.is_self && has_text(entry.note))
                noted_joins.push_back(SquadNoteNotification{
                    .account_name = member.account_name,
                    .character_name = member.character_name,
                    .note = entry.note,
                    .created_at = {},
                });
        }
        touch(member);
    }

    void MemberUpdated(const SquadMember &member)
    {
        if (member.account_name.empty())
            return;

        std::lock_guard<std::mutex> lock(mutex);
        squad[member.account_name] = member;
        touch(member);
    }

    void MemberLeft(const std::string &account_name)
    {
        std::lock_guard<std::mutex> lock(mutex);
        squad.erase(account_name);
    }

    void ClearSquad()
    {
        std::lock_guard<std::mutex> lock(mutex);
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
        if (notes.erase(account_name) > 0)
            notes_dirty = true;
    }

    MergeResult MergeFile(const std::filesystem::path &source, const std::filesystem::path &own_path)
    {
        MergeResult result;
        std::map<std::string, AccountNote> incoming;
        try
        {
            std::ifstream file(source);
            const auto parsed = json::parse(file);
            if (parsed.is_object())
            {
                for (const auto &[account_name, entry] : parsed.items())
                {
                    if (account_name.empty() || !entry.is_object())
                        continue;

                    auto account_note = entry.get<AccountNote>();
                    if (has_text(account_note.note))
                        incoming.emplace(account_name, std::move(account_note));
                }
            }
        }
        catch (const std::exception &)
        {
            result.error = "That file is not a valid squad notes file.";
            return result;
        }

        if (incoming.empty())
        {
            result.error = "No squad notes found in that file.";
            return result;
        }

        std::lock_guard<std::mutex> lock(mutex);
        auto merged = notes;
        for (const auto &[account_name, theirs] : incoming)
        {
            auto &mine = merged[account_name];
            auto note = merge_note_texts(mine.note, theirs.note);
            if (!has_text(mine.note))
                ++result.added;
            else if (note != mine.note)
                ++result.updated;
            mine.note = std::move(note);

            const auto theirs_is_newer = theirs.last_seen > mine.last_seen;
            if (theirs_is_newer)
                mine.last_seen = theirs.last_seen;
            if (mine.last_character.empty() || (theirs_is_newer && !theirs.last_character.empty()))
                mine.last_character = theirs.last_character;
            mine.times_seen = (std::max)(mine.times_seen, theirs.times_seen);
        }

        if (result.added + result.updated == 0)
            return result;

        std::error_code error;
        if (std::filesystem::exists(own_path, error))
        {
            const auto backup_path = own_path.parent_path() / ("squad_notes.backup-" + now_timestamp("%Y%m%d-%H%M%S") + ".json");
            std::filesystem::copy_file(own_path, backup_path, std::filesystem::copy_options::overwrite_existing, error);
        }
        if (error)
            return MergeResult{.error = "Your notes could not be backed up, so nothing was merged."};

        notes = std::move(merged);
        notes_dirty = true;
        return result;
    }

    std::vector<SquadNoteNotification> TakeNotedJoins()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return std::exchange(noted_joins, {});
    }
}
