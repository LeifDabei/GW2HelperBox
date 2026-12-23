#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <ctime>
#include <filesystem>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>

#include "SquadNotes.h"
#include "SquadNotesSync.h"
#include "Types.h"

namespace
{
    constexpr std::wstring_view FILE_PREFIX = L"gw2hb_notes_";
    constexpr auto SYNC_INTERVAL = std::chrono::seconds(30);

    struct SyncConfig
    {
        std::filesystem::path folder;
        std::string name;
        std::string id;

        std::filesystem::path own_file() const
        {
            return folder / (std::wstring(FILE_PREFIX) + std::wstring(id.begin(), id.end()) + L".json");
        }
    };
    using SharedFiles = std::map<std::filesystem::path, SharedNotes>;

    std::mutex mutex;
    std::condition_variable wake;
    /* never destroyed: a still running thread would terminate the game if it exits without unloading us */
    auto &worker = *new std::thread;
    std::optional<SyncConfig> pending_config;
    bool sync_requested = false;
    bool stop_requested = false;
    SquadNotesSync::Status current_status;

    std::string local_time()
    {
        const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        std::tm local{};
        if (localtime_s(&local, &now) != 0)
            return {};

        return std::format("{:02}:{:02}", local.tm_hour, local.tm_min);
    }

    bool read_shared_folder(const SyncConfig &config, SharedFiles &known_files, SquadNotesSync::Status &status)
    {
        std::error_code error;
        SharedFiles files;
        auto unreadable_files = 0;
        auto entry = std::filesystem::directory_iterator(config.folder, error);
        for (; !error && entry != std::filesystem::directory_iterator{}; entry.increment(error))
        {
            const auto &path = entry->path();
            if (!path.filename().wstring().starts_with(FILE_PREFIX) || path.extension() != L".json")
                continue;

            if (auto shared = SquadNotes::ReadSharedNotes(path); shared.has_value() && !shared->id.empty() && !shared->name.empty())
            {
                files[path] = std::move(*shared);
                continue;
            }

            /* keep the last good version while a file is still being downloaded */
            ++unreadable_files;
            if (const auto known = known_files.find(path); known != known_files.end())
                files[path] = known->second;
        }
        if (error)
            return false;
        known_files = std::move(files);

        /* cloud clients create conflict copies of the same file, so only the newest one per person counts */
        std::map<std::string, const SharedNotes *> newest;
        for (const auto &[path, shared] : known_files)
        {
            auto &current = newest[shared.id];
            if (current == nullptr || shared.updated > current->updated)
                current = &shared;
        }
        if (const auto own = newest.find(config.id); own != newest.end())
        {
            SquadNotes::RestoreNotes(*own->second);
            newest.erase(own);
        }

        std::vector<SharedNotes> friends;
        status.friends.clear();
        status.unreadable_files = unreadable_files;
        for (const auto &[id, shared] : newest)
        {
            status.friends.push_back(shared->name);
            friends.push_back(*shared);
        }
        SquadNotes::SetSyncedNotes(std::move(friends));
        return true;
    }

    bool share_own_notes(const SyncConfig &config, SharedFiles &known_files)
    {
        const auto known = known_files.find(config.own_file());
        const auto is_known = known != known_files.end();
        /* our account name is not known before RTAPI is loaded */
        const auto name = config.name.empty() && is_known ? known->second.name : config.name;
        if (name.empty())
            return true;

        auto own = SquadNotes::OwnNotes(config.id, name);
        if (is_known && known->second.name == own.name && known->second.notes == own.notes)
            return true;
        if (!SquadNotes::WriteSharedNotes(config.own_file(), own))
            return false;

        known_files[config.own_file()] = std::move(own);
        return true;
    }

    /* Returns an error message, or an empty string on success. */
    std::string sync_once(const SyncConfig &config, SharedFiles &known_files, SquadNotesSync::Status &status, const bool stopping)
    {
        try
        {
            /* when stopping only our own last changes still matter, and only if we know what is in the folder */
            if (stopping && status.last_sync.empty())
                return {};
            if (!stopping && !read_shared_folder(config, known_files, status))
                return "The shared folder cannot be read.";
            if (!share_own_notes(config, known_files))
                return "Your notes could not be written to the shared folder.";

            status.last_sync = local_time();
            return {};
        }
        catch (const std::exception &exception)
        {
            return std::string("Sync failed: ") + exception.what();
        }
    }

    /* Returns false while the file is in use or its folder cannot be reached. */
    bool remove_left_file(const std::filesystem::path &file)
    {
        std::error_code error;
        std::filesystem::remove(file, error);
        return !error && std::filesystem::exists(file.parent_path(), error);
    }

    void run()
    {
        SyncConfig config;
        SharedFiles known_files;
        std::vector<std::filesystem::path> left_files;
        SquadNotesSync::Status status;
        auto stopping = false;

        while (!stopping)
        {
            std::optional<SyncConfig> next_config;
            {
                std::unique_lock<std::mutex> lock(mutex);
                current_status = status;
                wake.wait_for(lock, SYNC_INTERVAL, []
                              { return stop_requested || sync_requested || pending_config.has_value(); });
                next_config = std::exchange(pending_config, std::nullopt);
                sync_requested = false;
                stopping = stop_requested;
            }

            if (next_config.has_value())
            {
                if (config.folder != next_config->folder)
                {
                    if (!config.folder.empty())
                        left_files.push_back(config.own_file());
                    known_files.clear();
                    status = {};
                }
                config = std::move(*next_config);
            }

            std::erase_if(left_files, [&](const std::filesystem::path &file)
                          { return file == config.own_file() || remove_left_file(file); });
            status.removal_pending = !left_files.empty();

            if (config.folder.empty())
                SquadNotes::SetSyncedNotes({});
            else
                status.error = sync_once(config, known_files, status, stopping);
        }
    }
}

namespace SquadNotesSync
{
    void Configure(const std::string &folder_utf8, const std::string &name, const std::string &id)
    {
        if (!worker.joinable())
        {
            if (folder_utf8.empty())
                return;

            stop_requested = false;
            worker = std::thread(run);
        }

        {
            std::lock_guard<std::mutex> lock(mutex);
            pending_config = SyncConfig{std::u8string(folder_utf8.begin(), folder_utf8.end()), name, id};
        }
        wake.notify_all();
    }

    void SyncNow()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            sync_requested = true;
        }
        wake.notify_all();
    }

    Status GetStatus()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return current_status;
    }

    void Shutdown()
    {
        if (!worker.joinable())
            return;

        {
            std::lock_guard<std::mutex> lock(mutex);
            stop_requested = true;
        }
        wake.notify_all();

        /* a cloud folder can block for as long as a download takes, so give up on it after a moment */
        for (auto timeout = 2000; WaitForSingleObject(worker.native_handle(), timeout) == WAIT_TIMEOUT; timeout = 100)
            CancelSynchronousIo(worker.native_handle());
        worker.join();
    }
}
