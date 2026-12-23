#include "SkillCastTracker.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "GameContext.h"

namespace
{
    using Address = MemoryScanner::Address;

    /* offsets of the game client from 2026-12-17 */
    constexpr Address CONTEXT_CHARACTER_CONTEXT = 0x98;
    constexpr Address CHARACTER_CONTEXT_CHARACTER = 0x98;
    constexpr Address TABLE_GET_CONTROLLED_CHARACTER = 0x68;
    constexpr Address CHARACTER_FLAGS = 0x178;
    constexpr Address CHARACTER_SPEED = 0x250;
    constexpr Address CHARACTER_ACTIVE_ORDERS = 0x4d8;
    constexpr Address ORDER_TYPE = 0x10;
    constexpr Address ORDER_STATUS = 0x14;
    constexpr Address ORDER_SEQUENCE = 0x20;
    constexpr Address ORDER_SKILL = 0x78;
    constexpr Address ORDER_SLOT = 0x80;
    constexpr Address ORDER_TIMELINE = 0x90;
    constexpr Address ORDER_TIMELINE_FLAGS = 0xac;
    constexpr Address ORDER_STEP = 0xf4;
    constexpr Address ORDER_READ_SIZE = 0xf8;
    constexpr Address SKILL_ID = 0x28;
    constexpr Address SKILL_DATA_KIND = 0x58;
    constexpr Address SKILL_DATA = 0x60;
    constexpr Address DATA_UNDERWATER_TIMELINE = 0x8;
    constexpr Address DATA_FLAGS = 0x70;
    constexpr Address DATA_LOOP_STEPS = 0x80;
    constexpr Address DATA_UNDERWATER_LOOP_STEPS = 0x88;
    constexpr Address DATA_READ_SIZE = 0x8c;
    constexpr Address TIMELINE_STEP_COUNT = 0x20;
    constexpr Address TIMELINE_STEPS = 0x24;
    constexpr Address TIMELINE_TRIGGER_COUNT = 0x2c;
    constexpr Address TIMELINE_TRIGGERS = 0x30;
    constexpr Address TIMELINE_READ_SIZE = 0x38;
    constexpr Address STEP_FLAGS = 0x5;
    constexpr Address STEP_DURATION = 0x9;
    constexpr Address STEP_OTHER_DURATION = 0x11;
    constexpr Address STEP_SIZE = 0x19;
    constexpr Address TRIGGER_TIME = 0x1;
    constexpr Address TRIGGER_SIZE = 0x9;

    constexpr std::uint32_t CHARACTER_IS_VALID = 0x10;
    constexpr std::uint32_t ORDER_TYPE_SKILL = 0x78;
    constexpr std::uint32_t STATUS_STEP_RUNNING = 0x100;
    constexpr std::uint32_t STATUS_CONTROL_RETURNED = 0x400;
    constexpr std::uint32_t STATUS_STARTED = 0x1000;
    constexpr std::uint32_t STATUS_ENDED = 0x2000;
    constexpr std::uint32_t TIMELINE_IS_UNDERWATER = 0x2;
    constexpr std::uint32_t DATA_IGNORES_SPEED = 0x10000;
    constexpr std::uint32_t STEP_LOOP_BEGIN = 0x10;
    constexpr std::uint32_t STEP_LOOP_END = 0x20;
    constexpr std::uint8_t TRIGGER_CONTROL_RETURNED = 0;
    constexpr std::uint8_t TRIGGER_HIT = 3;

    constexpr std::uint32_t MAX_STEPS = 1000;
    constexpr std::uint32_t MAX_TRIGGERS = 1000;
    constexpr std::uint32_t MAX_LOOP_STEPS = 10000;
    constexpr std::int64_t SERVER_TICK = 40;
    constexpr double MAX_SPEED = 10.0;

    constexpr auto SEARCH_INTERVAL = std::chrono::seconds(1);

    /* machine code of the function that returns the own character, it contains the offsets 0x98 and 0x178 */
    constexpr std::array<std::uint8_t, 29> GET_CONTROLLED_CHARACTER = {
        0x48, 0x8b, 0x81, 0x98, 0x00, 0x00, 0x00, 0x48, 0x85, 0xc0, 0x74, 0x0e, 0x8b, 0x88, 0x78,
        0x01, 0x00, 0x00, 0xc0, 0xe9, 0x04, 0xf6, 0xc1, 0x01, 0x75, 0x02, 0x33, 0xc0, 0xc3};

    template <typename Value>
    Value field(const MemoryScanner::ReadResult &result, const Address offset)
    {
        Value value{};
        std::memcpy(&value, result.bytes.data() + offset, sizeof(Value));
        return value;
    }

    struct Loop
    {
        std::int64_t end_time = 0;
        std::int64_t shift = 0;
    };

    /* triggers behind the repeated steps come later than their time in the timeline says */
    Loop loop_of(const std::vector<std::int64_t> &durations, const std::optional<std::size_t> begin, const std::optional<std::size_t> end, const std::uint32_t loop_steps)
    {
        if (!begin.has_value() || !end.has_value() || *begin > *end)
            return {};

        const auto length = *end - *begin + 1;
        Loop loop;
        for (std::size_t index = 0; index <= *end; ++index)
        {
            loop.end_time += durations[index];
            if (loop_steps == 0 && index >= *begin)
                loop.shift -= durations[index];
        }
        for (std::size_t step = length; step < loop_steps; ++step)
            loop.shift += durations[*begin + step % length];
        return loop;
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

    /* only the main thread has the characters */
    for (const auto slot : GameContext::Slots(m_scanner))
    {
        if (ReadCharacterContext(slot) != 0)
            return slot;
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

std::optional<SkillCastTracker::SkillTiming> SkillCastTracker::ReadTiming(const Address skill, const Address timeline, const bool is_underwater) const
{
    const auto data_kind = m_scanner.ReadValue<std::uint32_t>(skill + SKILL_DATA_KIND);
    const auto data_address = data_kind == 0u ? m_scanner.ReadValue<Address>(skill + SKILL_DATA).value_or(0) : 0;
    if (data_address == 0 || timeline == 0)
        return std::nullopt;

    const auto data = m_scanner.Read(data_address, DATA_READ_SIZE);
    const auto header = m_scanner.Read(timeline, TIMELINE_READ_SIZE);
    if (!data || !header)
        return std::nullopt;

    const auto uses_underwater_timeline = is_underwater && field<Address>(data, DATA_UNDERWATER_TIMELINE) != 0;
    const auto loop_steps = field<std::uint32_t>(data, uses_underwater_timeline ? DATA_UNDERWATER_LOOP_STEPS : DATA_LOOP_STEPS);
    const auto step_count = field<std::uint32_t>(header, TIMELINE_STEP_COUNT);
    const auto trigger_count = field<std::uint32_t>(header, TIMELINE_TRIGGER_COUNT);
    if (step_count == 0 || step_count > MAX_STEPS || trigger_count > MAX_TRIGGERS || loop_steps > MAX_LOOP_STEPS)
        return std::nullopt;

    SkillTiming timing{.step_count = step_count, .ignores_speed = (field<std::uint32_t>(data, DATA_FLAGS) & DATA_IGNORES_SPEED) != 0};
    if (trigger_count == 0)
        return timing;

    const auto steps = m_scanner.Read(field<Address>(header, TIMELINE_STEPS), step_count * STEP_SIZE);
    const auto triggers = m_scanner.Read(field<Address>(header, TIMELINE_TRIGGERS), trigger_count * TRIGGER_SIZE);
    if (!steps || !triggers)
        return std::nullopt;

    std::vector<std::int64_t> durations;
    std::optional<std::size_t> loop_begin;
    std::optional<std::size_t> loop_end;
    for (std::size_t index = 0; index < step_count; ++index)
    {
        const auto step = index * STEP_SIZE;
        auto duration_address = field<Address>(steps, step + STEP_DURATION);
        if (duration_address == 0)
            duration_address = field<Address>(steps, step + STEP_OTHER_DURATION);

        const auto duration = m_scanner.ReadValue<std::uint32_t>(duration_address);
        if (!duration.has_value())
            return std::nullopt;

        durations.push_back(*duration);
        const auto flags = field<std::uint32_t>(steps, step + STEP_FLAGS);
        if ((flags & STEP_LOOP_BEGIN) != 0)
            loop_begin = index;
        if ((flags & STEP_LOOP_END) != 0)
            loop_end = index;
    }

    const auto loop = loop_of(durations, loop_begin, loop_end, loop_steps);
    std::int64_t first_effect = 0;
    std::int64_t last_hit = 0;
    for (std::size_t index = 0; index < trigger_count; ++index)
    {
        const auto type = triggers.bytes[index * TRIGGER_SIZE];
        std::int64_t time = field<std::uint32_t>(triggers, index * TRIGGER_SIZE + TRIGGER_TIME);
        if (type == TRIGGER_CONTROL_RETURNED || time == 0)
            continue;
        if (time > loop.end_time)
            time += loop.shift;

        if (first_effect == 0)
            first_effect = (time / SERVER_TICK + 1) * SERVER_TICK;
        if (type == TRIGGER_HIT)
            last_hit = (std::max)(last_hit, time);
    }

    timing.effect_time = std::chrono::milliseconds(last_hit > 0 ? (std::min)(first_effect, last_hit) : first_effect);
    return timing;
}

double SkillCastTracker::ReadSpeed(const Address character) const
{
    const auto speed = m_scanner.ReadValue<float>(character + CHARACTER_SPEED).value_or(1.0f);
    return std::isfinite(speed) && speed > 0.0f && speed <= MAX_SPEED ? speed : 1.0;
}

void SkillCastTracker::Advance(ActiveCast &active, const double speed)
{
    const auto now = std::chrono::steady_clock::now();
    const auto ignores_speed = active.timing.has_value() && active.timing->ignores_speed;
    active.progress += Milliseconds(now - active.last_update) * (ignores_speed ? 1.0 : speed);
    active.last_update = now;

    auto &cast = active.cast;
    cast.duration = std::chrono::duration_cast<std::chrono::milliseconds>(now - cast.start);
    cast.progress = std::chrono::duration_cast<std::chrono::milliseconds>(active.progress);
}

SkillCastResult SkillCastTracker::Result(const ActiveCast &active)
{
    const auto &timing = active.timing;
    const auto status = active.cast.status;
    const auto is_last_step = !timing.has_value() || active.step + 1 >= timing->step_count;
    const auto last_step_done = is_last_step && (status & STATUS_STARTED) != 0 && (status & STATUS_STEP_RUNNING) == 0;
    const auto is_instant = timing.has_value() && timing->effect_time.count() == 0;
    if ((status & STATUS_ENDED) != 0 || last_step_done || is_instant)
        return SkillCastResult::Completed;

    /* the control can return long after the hit, so the status alone would report casts as cancelled that did hit */
    const auto has_fired = timing.has_value() ? active.progress + Milliseconds(SERVER_TICK) > timing->effect_time
                                              : (status & STATUS_CONTROL_RETURNED) != 0;
    return has_fired ? SkillCastResult::Fired : SkillCastResult::Cancelled;
}

void SkillCastTracker::Finish(std::optional<ActiveCast> &active)
{
    auto &cast = active->cast;
    cast.result = Result(*active);

    m_finished.push_back(cast);
    if (m_finished.size() > MAX_CASTS)
        m_finished.pop_front();
    active.reset();
}

void SkillCastTracker::UpdateOrder(std::optional<ActiveCast> &active, const Address order_slot, const double speed)
{
    const auto order_address = m_scanner.ReadValue<Address>(order_slot);
    if (!order_address.has_value())
        return;

    const auto order = *order_address != 0 ? m_scanner.Read(*order_address, ORDER_READ_SIZE) : MemoryScanner::ReadResult{};
    const auto is_skill = *order_address != 0 && order && field<std::uint32_t>(order, ORDER_TYPE) == ORDER_TYPE_SKILL;
    const auto sequence = is_skill ? field<std::uint32_t>(order, ORDER_SEQUENCE) : 0;

    if (active.has_value())
        Advance(*active, speed);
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

        const auto is_underwater = (field<std::uint32_t>(order, ORDER_TIMELINE_FLAGS) & TIMELINE_IS_UNDERWATER) != 0;
        active = ActiveCast{*order_address, sequence};
        active->timing = ReadTiming(skill, field<Address>(order, ORDER_TIMELINE), is_underwater);
        active->last_update = std::chrono::steady_clock::now();
        active->cast.skill_id = *skill_id;
        active->cast.slot = field<std::uint32_t>(order, ORDER_SLOT);
        active->cast.start = active->last_update;
        if (active->timing.has_value())
            active->cast.effect_time = active->timing->effect_time;
    }

    active->step = field<std::uint32_t>(order, ORDER_STEP);
    active->cast.status = field<std::uint32_t>(order, ORDER_STATUS) | (active->cast.status & (STATUS_CONTROL_RETURNED | STATUS_ENDED));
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

    const auto speed = ReadSpeed(character);
    for (std::size_t index = 0; index < m_active.size(); ++index)
        UpdateOrder(m_active[index], character + CHARACTER_ACTIVE_ORDERS + index * sizeof(Address), speed);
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
