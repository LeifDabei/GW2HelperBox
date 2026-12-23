#include "GameContext.h"

#include <windows.h>

#include <tlhelp32.h>

#include <algorithm>
#include <optional>

namespace
{
    using Address = GameContext::Address;

    constexpr Address TEB_TLS_ARRAY = 0x58;
    constexpr Address TLS_CONTEXT = 0x10;

    struct ThreadInformation
    {
        LONG exit_status;
        void *teb;
        void *process_id;
        void *thread_id;
        ULONG_PTR affinity_mask;
        LONG priority;
        LONG base_priority;
    };
    using QueryThread = LONG(NTAPI *)(HANDLE, int, void *, ULONG, ULONG *);

    std::optional<std::uint32_t> executable_tls_index()
    {
        const auto base = MemoryScanner::ExecutableBaseAddress();
        const auto *dos_header = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
        const auto *nt_headers = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos_header->e_lfanew);
        const auto &directory = nt_headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
        if (directory.VirtualAddress == 0 || directory.Size < sizeof(IMAGE_TLS_DIRECTORY))
            return std::nullopt;

        const auto *tls = reinterpret_cast<const IMAGE_TLS_DIRECTORY *>(base + directory.VirtualAddress);
        return *reinterpret_cast<const std::uint32_t *>(tls->AddressOfIndex);
    }

    std::vector<Address> thread_environment_blocks()
    {
        std::vector<Address> blocks;
        const auto ntdll = GetModuleHandleW(L"ntdll.dll");
        const auto query_thread = ntdll != nullptr ? reinterpret_cast<QueryThread>(GetProcAddress(ntdll, "NtQueryInformationThread")) : nullptr;
        const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (query_thread == nullptr || snapshot == INVALID_HANDLE_VALUE)
            return blocks;

        THREADENTRY32 entry{};
        entry.dwSize = sizeof(entry);
        for (auto found = Thread32First(snapshot, &entry); found; found = Thread32Next(snapshot, &entry))
        {
            if (entry.th32OwnerProcessID != GetCurrentProcessId())
                continue;

            const auto thread = OpenThread(THREAD_QUERY_INFORMATION, FALSE, entry.th32ThreadID);
            if (thread == nullptr)
                continue;

            ThreadInformation information{};
            if (query_thread(thread, 0, &information, sizeof(information), nullptr) >= 0 && information.teb != nullptr)
                blocks.push_back(reinterpret_cast<Address>(information.teb));
            CloseHandle(thread);
        }

        CloseHandle(snapshot);
        return blocks;
    }
}

std::vector<GameContext::Address> GameContext::Slots(const MemoryScanner &scanner)
{
    std::vector<Address> slots;
    const auto tls_index = executable_tls_index();
    if (!tls_index.has_value())
        return slots;

    for (const auto block : thread_environment_blocks())
    {
        const auto tls_array = scanner.ReadValue<Address>(block + TEB_TLS_ARRAY).value_or(0);
        if (tls_array == 0)
            continue;

        const auto tls_data = scanner.ReadValue<Address>(tls_array + *tls_index * sizeof(Address)).value_or(0);
        if (tls_data != 0)
            slots.push_back(tls_data + TLS_CONTEXT);
    }
    return slots;
}

bool GameContext::HasCode(const MemoryScanner &scanner, const Address object, const Address table_offset, const Address code_offset,
                          const std::span<const std::uint8_t> code)
{
    const auto table = scanner.ReadValue<Address>(object).value_or(0);
    const auto function = table != 0 ? scanner.ReadValue<Address>(table + table_offset).value_or(0) : 0;
    if (function == 0)
        return false;

    const auto found = scanner.Read(function + code_offset, code.size());
    return found && std::ranges::equal(found.bytes, code);
}
