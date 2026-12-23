#include "SkillCastTracker.h"

#include <windows.h>

#include <tlhelp32.h>

#include <algorithm>
#include <cstring>

namespace
{
    using Address = MemoryScanner::Address;

    /* offsets of the game client from 2026-12-17 */
    constexpr Address TEB_TLS_ARRAY = 0x58;
    constexpr Address TLS_CONTEXT = 0x10;
    constexpr Address CONTEXT_CHARACTER_CONTEXT = 0x98;
    constexpr Address CHARACTER_CONTEXT_CHARACTER = 0x98;
    constexpr Address TABLE_GET_CONTROLLED_CHARACTER = 0x68;
    constexpr Address CHARACTER_FLAGS = 0x178;
    constexpr Address CHARACTER_ACTIVE_ORDERS = 0x4d8;
    constexpr Address ORDER_TYPE = 0x10;
    constexpr Address ORDER_STATUS = 0x14;
    constexpr Address ORDER_SEQUENCE = 0x20;
    constexpr Address ORDER_SKILL = 0x78;
    constexpr Address ORDER_SLOT = 0x80;
    constexpr Address ORDER_READ_SIZE = 0x84;
    constexpr Address SKILL_ID = 0x28;

    constexpr std::uint32_t CHARACTER_IS_VALID = 0x10;
    constexpr std::uint32_t ORDER_TYPE_SKILL = 0x78;
    constexpr std::uint32_t STATUS_STEP_RUNNING = 0x100;
    constexpr std::uint32_t STATUS_FIRED = 0x400;
    constexpr std::uint32_t STATUS_STARTED = 0x1000;
    constexpr std::uint32_t STATUS_ENDED = 0x2000;

    constexpr auto SEARCH_INTERVAL = std::chrono::seconds(1);

    /* machine code of the function that returns the own character, it contains the offsets 0x98 and 0x178 */
    constexpr std::array<std::uint8_t, 29> GET_CONTROLLED_CHARACTER = {
        0x48, 0x8b, 0x81, 0x98, 0x00, 0x00, 0x00, 0x48, 0x85, 0xc0, 0x74, 0x0e, 0x8b, 0x88, 0x78,
        0x01, 0x00, 0x00, 0xc0, 0xe9, 0x04, 0xf6, 0xc1, 0x01, 0x75, 0x02, 0x33, 0xc0, 0xc3};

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

    template <typename Value>
    Value field(const MemoryScanner::ReadResult &result, const Address offset)
    {
        Value value{};
        std::memcpy(&value, result.bytes.data() + offset, sizeof(Value));
        return value;
    }
}

bool SkillCastTracker::IsCharacterContext(const Address character_context)
{
    const auto table = m_scanner.ReadValue<Address>(character_context).value_or(0);
    if (table == 0)
        return false;
    if (table == m_character_context_table)
        return true;

    const auto function = m_scanner.ReadValue<Address>(table + TABLE_GET_CONTROLLED_CHARACTER).value_or(0);
    const auto code = m_scanner.Read(function, GET_CONTROLLED_CHARACTER.size());
    if (!code || !std::ranges::equal(code.bytes, GET_CONTROLLED_CHARACTER))
        return false;

    m_character_context_table = table;
    return true;
}

SkillCastTracker::Address SkillCastTracker::ReadCharacterContext(const Address context_slot)
{
    const auto context = m_scanner.ReadValue<Address>(context_slot).value_or(0);
    if (context == 0)
        return 0;

    const auto character_context = m_scanner.ReadValue<Address>(context + CONTEXT_CHARACTER_CONTEXT).value_or(0);
    return character_context != 0 && IsCharacterContext(character_context) ? character_context : 0;
}

SkillCastTracker::Address SkillCastTracker::FindContextSlot()
{
    const auto now = std::chrono::steady_clock::now();
    if (m_last_search.has_value() && now - *m_last_search < SEARCH_INTERVAL)
        return 0;
    m_last_search = now;

    const auto tls_index = executable_tls_index();
    if (!tls_index.has_value())
        return 0;

    /* the game stores its context per thread, only the main thread has the characters */
    for (const auto block : thread_environment_blocks())
    {
        const auto tls_array = m_scanner.ReadValue<Address>(block + TEB_TLS_ARRAY).value_or(0);
        if (tls_array == 0)
            continue;

        const auto tls_data = m_scanner.ReadValue<Address>(tls_array + *tls_index * sizeof(Address)).value_or(0);
        if (tls_data != 0 && ReadCharacterContext(tls_data + TLS_CONTEXT) != 0)
            return tls_data + TLS_CONTEXT;
    }

    return 0;
}

SkillCastTracker::Address SkillCastTracker::FindCharacter()
{
    auto character_context = m_context_slot != 0 ? ReadCharacterContext(m_context_slot) : 0;
    if (character_context == 0)
    {
        m_context_slot = FindContextSlot();
        character_context = m_context_slot != 0 ? ReadCharacterContext(m_context_slot) : 0;
    }
    if (character_context == 0)
    {
        m_state = State::Searching;
        return 0;
    }

    const auto character = m_scanner.ReadValue<Address>(character_context + CHARACTER_CONTEXT_CHARACTER).value_or(0);
    const auto flags = character != 0 ? m_scanner.ReadValue<std::uint32_t>(character + CHARACTER_FLAGS).value_or(0) : 0;
    const auto is_valid = (flags & CHARACTER_IS_VALID) != 0;
    m_state = is_valid ? State::Tracking : State::WaitingForCharacter;
    return is_valid ? character : 0;
}

void SkillCastTracker::Finish(std::optional<ActiveCast> &active)
{
    auto &cast = active->cast;
    cast.duration = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - cast.start);

    const auto last_step_done = (cast.status & STATUS_STARTED) != 0 && (cast.status & STATUS_STEP_RUNNING) == 0;
    if ((cast.status & STATUS_ENDED) != 0 || last_step_done)
        cast.result = SkillCastResult::Completed;
    else if ((cast.status & STATUS_FIRED) != 0)
        cast.result = SkillCastResult::Fired;
    else
        cast.result = SkillCastResult::Cancelled;

    m_finished.push_back(cast);
    if (m_finished.size() > MAX_CASTS)
        m_finished.pop_front();
    active.reset();
}

void SkillCastTracker::UpdateOrder(std::optional<ActiveCast> &active, const Address order_slot)
{
    const auto order_address = m_scanner.ReadValue<Address>(order_slot);
    if (!order_address.has_value())
        return;

    const auto order = *order_address != 0 ? m_scanner.Read(*order_address, ORDER_READ_SIZE) : MemoryScanner::ReadResult{};
    const auto is_skill = *order_address != 0 && order && field<std::uint32_t>(order, ORDER_TYPE) == ORDER_TYPE_SKILL;
    const auto sequence = is_skill ? field<std::uint32_t>(order, ORDER_SEQUENCE) : 0;

    if (active.has_value() && (!is_skill || active->order != *order_address || active->sequence != sequence))
        Finish(active);
    if (!is_skill)
        return;

    if (!active.has_value())
    {
        const auto skill = field<Address>(order, ORDER_SKILL);
        const auto skill_id = skill != 0 ? m_scanner.ReadValue<std::uint32_t>(skill + SKILL_ID) : std::nullopt;
        if (!skill_id.has_value())
            return;

        active = ActiveCast{*order_address, sequence};
        active->cast.skill_id = *skill_id;
        active->cast.slot = field<std::uint32_t>(order, ORDER_SLOT);
        active->cast.start = std::chrono::steady_clock::now();
    }

    active->cast.status = field<std::uint32_t>(order, ORDER_STATUS) | (active->cast.status & (STATUS_FIRED | STATUS_ENDED));
}

void SkillCastTracker::Update()
{
    const auto character = FindCharacter();
    if (character != m_character)
    {
        for (auto &active : m_active)
            active.reset();
        m_character = character;
    }
    if (character == 0)
        return;

    for (std::size_t index = 0; index < m_active.size(); ++index)
        UpdateOrder(m_active[index], character + CHARACTER_ACTIVE_ORDERS + index * sizeof(Address));
}

void SkillCastTracker::Stop()
{
    for (auto &active : m_active)
        active.reset();
    m_character = 0;
    m_context_slot = 0;
    m_last_search.reset();
    m_state = State::Searching;
}

void SkillCastTracker::Clear()
{
    m_finished.clear();
}

std::vector<SkillCast> SkillCastTracker::Casts() const
{
    std::vector<SkillCast> casts;
    const auto now = std::chrono::steady_clock::now();
    for (const auto &active : m_active)
    {
        if (!active.has_value())
            continue;

        auto cast = active->cast;
        cast.duration = std::chrono::duration_cast<std::chrono::milliseconds>(now - cast.start);
        casts.push_back(cast);
    }

    casts.insert(casts.end(), m_finished.rbegin(), m_finished.rend());
    return casts;
}
