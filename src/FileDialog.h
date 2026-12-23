#ifndef FILEDIALOG_H
#define FILEDIALOG_H

#include <filesystem>
#include <optional>
#include <string>

/* JSON file and folder picker running on its own thread, so the game keeps rendering while it is open. */
namespace FileDialog
{
    /* Starts in the Downloads folder. */
    void OpenJson(const std::wstring &title);
    void OpenFolder(const std::wstring &title);
    bool IsOpen();
    /* Yields the picked path once; stays empty while the dialog is open and after a cancel. */
    std::optional<std::filesystem::path> TakeResult();
    /* Closes a dialog that is still open. Must run before the DLL is unloaded. */
    void Shutdown();
}

#endif
