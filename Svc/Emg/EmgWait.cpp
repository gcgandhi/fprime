// ======================================================================
// \title  EmgWait.cpp
// \brief  Bounded wait used by the blocking checks of Svc::Emg
// ======================================================================

#include <Fw/Time/TimeInterval.hpp>
#include <Os/Task.hpp>
#include <Svc/Emg/EmgWait.hpp>
#include <config/FppConstantsAc.hpp>

namespace Svc {

namespace {
constexpr U32 PERIOD_MS = static_cast<U32>(Svc::EmgCfg::POLL_PERIOD_MS);
constexpr U32 MS_PER_SECOND = 1000U;
constexpr U32 US_PER_MS = 1000U;
static_assert(PERIOD_MS > 0U, "a zero poll period would make every wait spin");
}  // namespace

EmgWait::EmgWait(U32 timeoutMs) : m_timeoutMs(timeoutMs), m_pauses(0), m_timer() {
    this->m_timer.start();
}

U32 EmgWait::maxPolls() const {
    // At least one poll per millisecond of the wait is never needed, so this bound is only reached when the
    // pauses or the clock misbehave
    return (this->m_timeoutMs == 0xFFFFFFFFU) ? this->m_timeoutMs : (this->m_timeoutMs + 1U);
}

bool EmgWait::isOver(bool clockWorks, U32 elapsedMs, U32 pauses, U32 timeoutMs) {
    if (clockWorks) {
        return elapsedMs >= timeoutMs;
    }
    // The clock failed, so count the time slept instead. Widened so a long wait cannot overflow the product.
    return (static_cast<U64>(pauses) * static_cast<U64>(PERIOD_MS)) >= static_cast<U64>(timeoutMs);
}

bool EmgWait::expired() {
    this->m_timer.stop();
    Fw::TimeInterval elapsed;
    const bool clockWorks = (this->m_timer.getTimeInterval(elapsed) == Os::RawTime::OP_OK);
    const U32 elapsedMs =
        clockWorks ? ((elapsed.getSeconds() * MS_PER_SECOND) + (elapsed.getUSeconds() / US_PER_MS)) : 0U;
    return isOver(clockWorks, elapsedMs, this->m_pauses, this->m_timeoutMs);
}

void EmgWait::pause() {
    // The delay only paces polling; whether it succeeded does not change the result, which expired() decides
    (void)Os::Task::delay(Fw::TimeInterval(PERIOD_MS / MS_PER_SECOND, (PERIOD_MS % MS_PER_SECOND) * US_PER_MS));
    this->m_pauses++;
}

}  // namespace Svc
