#ifndef SQUADNOTES_H
#define SQUADNOTES_H

#include <cstddef>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "Types.h"

/* Per-account notes, persisted next to settings.json, plus a best-effort view of the
   squad/party the player is currently in (built from the RTAPI group member events). */
namespace SquadNotes
{
    struct MergedPerson
    {
        std::string name;
        std::string updated; // local "YYYY-MM-DD"
        std::size_t note_count = 0;
    };

    void Load(const std::filesystem::path &path);
    void Save(const std::filesystem::path &path);

    /* Counts and announces new squad members and flushes pending note changes. Call once per frame. */
    void Tick(const std::filesystem::path &path);

    void MemberJoined(const SquadMember &member);
    void MemberUpdated(const SquadMember &member);
    void MemberLeft(const std::string &account_name);
    void ClearSquad();

    std::vector<SquadMember> CurrentSquad();
    std::map<std::string, AccountNote> AllNotes();
    std::string GetNote(const std::string &account_name);
    void SetNote(const std::string &account_name, const std::string &note);
    bool AddAccount(const std::string &account_name);
    void RemoveAccount(const std::string &account_name);

    /* Our saved notes, ready to be given to someone else. */
    SharedNotes OwnNotes(const std::string &id, const std::string &name);
    /* Brings our notes back from a file we shared, but only if squad_notes.json was damaged. */
    void RestoreNotes(const SharedNotes &own);
    bool WriteSharedNotes(const std::filesystem::path &path, const SharedNotes &shared);
    /* Also reads a plain squad_notes.json, which has no id and no name. */
    std::optional<SharedNotes> ReadSharedNotes(const std::filesystem::path &path);
    std::string CreateId();
    std::size_t CountTexts(const SharedNotes &shared);

    /* Notes merged from a file replace the previous ones of that person. Returns false if those are newer. */
    bool AddMergedNotes(SharedNotes shared);
    void RemoveMergedNotes(std::size_t index);
    std::vector<MergedPerson> MergedPeople();

    void SetSyncedNotes(std::vector<SharedNotes> shared_notes);
    /* Turns the synced notes into merged ones, so they stay when the sync is turned off. */
    void KeepSyncedNotes();
    /* What the merged and synced people wrote, the newest version per person. */
    FriendNotes AllFriendNotes();

    /* Members with a note from us or a friend who joined since the last call. */
    std::vector<SquadNoteNotification> TakeNotedJoins();
}

#endif
