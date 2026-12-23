#ifndef SQUADNOTESSYNC_H
#define SQUADNOTESSYNC_H

#include <string>
#include <vector>

/* Shares squad notes through a folder that a cloud client keeps in sync. Everyone writes only their own
   file and reads the others, so notes and stats stay separate per person. Runs on its own thread because
   cloud folders can block while a file is being downloaded. */
namespace SquadNotesSync
{
    struct Status
    {
        std::string last_sync; // local "HH:MM", empty until the first successful sync of this folder
        std::string error;
        std::vector<std::string> friends;
        int unreadable_files = 0;
        bool removal_pending = false; // our file is still in a folder we no longer use
    };

    /* An empty folder turns the sync off. Leaving a folder removes our own file from it. */
    void Configure(const std::string &folder_utf8, const std::string &name, const std::string &id);
    void SyncNow();
    Status GetStatus();
    /* Must run before the DLL is unloaded. */
    void Shutdown();
}

#endif
