// ======================================================================
// \title  EmgWait.hpp
// \brief  Bounded wait used by the blocking checks of Svc::Emg
// ======================================================================

#ifndef Svc_EmgWait_HPP
#define Svc_EmgWait_HPP

#include <Fw/FPrimeBasicTypes.hpp>
#include <Os/IntervalTimer.hpp>

namespace Svc {

//! Paces a polling loop and decides when its time is up
//!
//! Only test code calls these, on EMG's own thread, so pausing here never holds up a rate group.
class EmgWait {
  public:
    //! Start timing a wait of timeoutMs milliseconds
    explicit EmgWait(U32 timeoutMs);

    EmgWait(const EmgWait&) = delete;
    EmgWait& operator=(const EmgWait&) = delete;

    //! Upper bound on polls, so a loop ends even if the clock fails or a pause returns at once
    U32 maxPolls() const;

    //! True once the timeout has passed. If the clock cannot be read, time is counted in pauses instead
    bool expired();

    //! Sleep for one poll period
    void pause();

    //! Decide whether a wait is over
    //!
    //! \param clockWorks  whether the elapsed time could be read
    //! \param elapsedMs   elapsed time, meaningful only if clockWorks
    //! \param pauses      pauses made so far, used in place of the clock if it does not work
    //! \param timeoutMs   length of the wait
    static bool isOver(bool clockWorks, U32 elapsedMs, U32 pauses, U32 timeoutMs);

  private:
    U32 m_timeoutMs;            //!< length of the wait
    U32 m_pauses;               //!< pauses made so far, the fallback clock
    Os::IntervalTimer m_timer;  //!< started at construction
};

}  // namespace Svc

#endif
