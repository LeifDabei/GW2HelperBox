#include <windows.h>

#include <shobjidl.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <future>
#include <thread>
#include <utility>

#include "FileDialog.h"

namespace
{
    std::thread dialog_thread;
    std::atomic<DWORD> dialog_thread_id = 0;
    std::future<std::filesystem::path> dialog_result;

    std::filesystem::path show_json_dialog(HWND owner, const std::wstring &title)
    {
        Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
            return {};

        constexpr COMDLG_FILTERSPEC filters[] = {{L"JSON files (*.json)", L"*.json"}};
        FILEOPENDIALOGOPTIONS options = 0;
        dialog->GetOptions(&options);
        dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_NOCHANGEDIR);
        dialog->SetFileTypes(ARRAYSIZE(filters), filters);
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

    std::filesystem::path pick_json_file(const std::wstring &title, const RECT &game_rect)
    {
        dialog_thread_id = GetCurrentThreadId();
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)))
            return {};

        /* The hidden topmost owner keeps the dialog above the game. Using the game window itself as the
           owner would tie its input queue to this thread and block the game while the dialog is open. */
        const auto owner = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"STATIC", nullptr, WS_POPUP,
                                           game_rect.left, game_rect.top,
                                           game_rect.right - game_rect.left, game_rect.bottom - game_rect.top,
                                           nullptr, nullptr, nullptr, nullptr);
        auto path = show_json_dialog(owner, title);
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
    void OpenJson(const std::wstring &title)
    {
        if (IsOpen())
            return;

        RECT game_rect = {};
        GetWindowRect(GetForegroundWindow(), &game_rect);

        std::packaged_task<std::filesystem::path()> task([title, game_rect]()
                                                         { return pick_json_file(title, game_rect); });
        dialog_result = task.get_future();
        dialog_thread = std::thread(std::move(task));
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
            EnumThreadWindows(dialog_thread_id, close_visible_window, 0);

        dialog_thread.join();
        dialog_result = {};
    }
}
