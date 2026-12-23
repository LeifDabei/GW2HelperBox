#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

#include "MemoryScanner.h"

enum class SkillCastResult
{
    Running,
    Completed,
    Fired,
    Cancelled,
};

struct SkillCast
{
    std::uint32_t skill_id = 0;
    std::uint32_t slot = 0;
    std::uint32_t status = 0;
    SkillCastResult result = SkillCastResult::Running;
    std::chrono::steady_clock::time_point start;
    std::chrono::milliseconds duration{0};
};

class SkillCastTracker
{
public:
    enum class State
    {
        Searching,
        WaitingForCharacter,
        Tracking,
    };

    static constexpr std::size_t MAX_CASTS = 200;
    static constexpr std::uint32_t NO_SLOT = 0x17;

    void Update();
    void Stop();
    void Clear();

    [[nodiscard]] State CurrentState() const noexcept { return m_state; }
    [[nodiscard]] std::vector<SkillCast> Casts() const;

private:
    using Address = MemoryScanner::Address;

    struct ActiveCast
    {
        Address order = 0;
        std::uint32_t sequence = 0;
        SkillCast cast;
    };

    [[nodiscard]] bool IsCharacterContext(Address character_context);
    [[nodiscard]] Address ReadCharacterContext(Address context_slot);
    [[nodiscard]] Address FindContextSlot();
    [[nodiscard]] Address FindCharacter();
    void UpdateOrder(std::optional<ActiveCast> &active, Address order_slot);
    void Finish(std::optional<ActiveCast> &active);

    MemoryScanner m_scanner;
    State m_state = State::Searching;
    Address m_context_slot = 0;
    Address m_character_context_table = 0;
    Address m_character = 0;
    std::optional<std::chrono::steady_clock::time_point> m_last_search;
    std::array<std::optional<ActiveCast>, 2> m_active;
    std::deque<SkillCast> m_finished;
};
