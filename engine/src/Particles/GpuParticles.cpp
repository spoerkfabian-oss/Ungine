#include "Engine/Particles/GpuParticles.h"

#include <algorithm>

namespace Engine {

std::uint32_t GpuParticleFeed::Advance(float dt)
{
    m_Clock += dt;
    std::uint32_t died = 0;
    while (!m_Deaths.empty() && m_Deaths.top().at <= m_Clock) {
        const std::uint32_t slot = m_Deaths.top().slot;
        m_Deaths.pop();
        m_Used[slot] = false;
        m_Free.push(slot);
        --m_Alive;
        ++died;
    }
    while (m_SlotCount > 0 && !m_Used[m_SlotCount - 1])
        --m_SlotCount;
    // Nobody draws the effect: forget particles that lived and died unseen.
    if (m_Spawned.size() > std::size_t{m_MaxParticles} + 1024)
        std::erase_if(m_Spawned, [&](const Spawned& s) { return s.diesAt <= m_Clock; });
    if (m_Clock - m_WindowStart >= std::max(m_Window[0].lifetime, m_Window[1].lifetime)) {
        m_Window[1]   = m_Window[0];
        m_Window[0]   = {};
        m_WindowStart = m_Clock;
    }
    return died;
}

void GpuParticleFeed::Spawn(const GpuParticleState& state, float reach, float speed)
{
    std::uint32_t slot = m_NextSlot;
    if (!m_Free.empty()) {
        slot = m_Free.top();
        m_Free.pop();
    } else {
        ++m_NextSlot;
        m_Used.push_back(false);
    }
    m_Used[slot] = true;
    m_SlotCount  = std::max(m_SlotCount, slot + 1);
    ++m_Alive;
    const double diesAt = m_Clock + std::max(static_cast<double>(state.lifetime) - state.age, 0.0);
    m_Deaths.push({diesAt, slot});
    Spawned& s     = m_Spawned.emplace_back(Spawned{state, m_Clock, diesAt});
    s.state.slot   = slot;
    Window& window = m_Window[0];
    window.lo      = glm::min(window.lo, state.position - reach);
    window.hi      = glm::max(window.hi, state.position + reach);
    window.size    = std::max({window.size, std::abs(state.size.x), std::abs(state.size.y), std::abs(state.size.z)});
    window.speed   = std::max(window.speed, speed);
    window.lifetime = std::max(window.lifetime, state.lifetime);
}

bool GpuParticleFeed::Bounds(glm::vec3& lo, glm::vec3& hi) const
{
    lo = glm::min(m_Window[0].lo, m_Window[1].lo);
    hi = glm::max(m_Window[0].hi, m_Window[1].hi);
    return m_Alive > 0 && lo.x <= hi.x;
}

bool GpuParticleFeed::Take(Work& work)
{
    work.spawns.clear();
    if (m_TakenVersion == m_Version)
        return false;
    m_TakenVersion = m_Version;
    work.elapsed   = static_cast<float>(m_Clock - m_Taken);
    m_Taken        = m_Clock;
    // A slot reused while nobody drew appears twice: only its last particle is still alive.
    for (Spawned& s : m_Spawned) {
        if (s.diesAt <= m_Clock)
            continue;
        s.state.pending = static_cast<float>(m_Clock - s.spawnedAt);
        work.spawns.push_back(s.state);
    }
    m_Spawned.clear();
    std::rotate(m_Ranges.begin(), m_Ranges.end() - 1, m_Ranges.end());
    m_Ranges[0] = m_SlotCount;
    work.range  = *std::ranges::max_element(m_Ranges);
    return true;
}

} // namespace Engine
