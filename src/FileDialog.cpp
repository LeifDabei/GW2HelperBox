#include <windows.h>

#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <chrono>
#include <future>
#include <thread>
#include <utility>

#include "FileDialog.h"

namespace
{
    /* never destroyed: an open dialog would terminate the game if it exits without unloading us */
    auto &dialog_thread = *new std::thread;
    std::future<std::filesystem::path> dialog_result;

    std::filesystem::path show_dialog(HWND owner, const std::wstring &title, bool pick_folder)
    {
        Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
            return {};

        constexpr COMDLG_FILTERSPEC filters[] = {{L"JSON files (*.json)", L"*.json"}};
        FILEOPENDIALOGOPTIONS options = 0;
        dialog->GetOptions(&options);
        options |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST | FOS_NOCHANGEDIR;
        dialog->SetOptions(pick_folder ? options | FOS_PICKFOLDERS : options);
        if (!pick_folder)
        {
            dialog->SetFileTypes(ARRAYSIZE(filters), filters);
            Microsoft::WRL::ComPtr<IShellItem> downloads;
            if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_Downloads, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&downloads))))
                dialog->SetFolder(downloads.Get());
        }
        dialog->SetTitle(title.c_str());

        Microsoft::WRL::ComPtr<IShellItem> item;
        if (FAILED(dialog->Show(owner)) || FAILED(dialog->GetResult(&item)))
            return {};

        PWSTR raw_path = nullptr;
        if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw_path)))
            return {};

        auto path = std::filesystem::path(raw_path);
        CoTaskMemFree(raw_path);
        return path;
    }

    std::filesystem::path pick_path(const std::wstring &title, bool pick_folder, const RECT &game_rect)
    {
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)))
            return {};

        /* The hidden topmost owner keeps the dialog above the game. Using the game window itself as the
           owner would tie its input queue to this thread and block the game while the dialog is open. */
        const auto owner = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"STATIC", nullptr, WS_POPUP,
                                           game_rect.left, game_rect.top,
                                           game_rect.right - game_rect.left, game_rect.bottom - game_rect.top,
                                           nullptr, nullptr, nullptr, nullptr);
        auto path = show_dialog(owner, title, pick_folder);
        if (owner != nullptr)
            DestroyWindow(owner);

        CoUninitialize();
        return path;
    }

    BOOL CALLBACK close_visible_window(HWND window, LPARAM)
    {
        if (IsWindowVisible(window))
            PostMessageW(window, WM_CLOSE, 0, 0);
        return TRUE;
    }
}

namespace FileDialog
{
    static void open(const std::wstring &title, bool pick_folder)
    {
        if (IsOpen())
            return;

        RECT game_rect = {};
        GetWindowRect(GetForegroundWindow(), &game_rect);

        std::packaged_task<std::filesystem::path()> task([title, pick_folder, game_rect]()
                                                         { return pick_path(title, pick_folder, game_rect); });
        dialog_result = task.get_future();
        dialog_thread = std::thread(std::move(task));
    }

    void OpenJson(const std::wstring &title)
    {
        open(title, false);
    }

    void OpenFolder(const std::wstring &title)
    {
        open(title, true);
    }

    bool IsOpen()
    {
        return dialog_result.valid();
    }

    std::optional<std::filesystem::path> TakeResult()
    {
        if (!IsOpen() || dialog_result.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return std::nullopt;

        dialog_thread.join();
        auto path = dialog_result.get();
        if (path.empty())
            return std::nullopt;

        return path;
    }

    void Shutdown()
    {
        if (!IsOpen())
            return;

        while (dialog_result.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready)
            EnumThreadWindows(GetThreadId(dialog_thread.native_handle()), close_visible_window, 0);

        dialog_thread.join();
        dialog_result = {};
    }
}
