// ======================================================================
// \title  EmgFatalLog.hpp
// \brief  FATAL ids that Svc::Emg keeps across a warm reset, written without a lock
// ======================================================================

#ifndef Svc_EmgFatalLog_HPP
#define Svc_EmgFatalLog_HPP

#include <Fw/FPrimeBasicTypes.hpp>
#include <Svc/Emg/EmgPersistentState.hpp>
#include <atomic>
#include <config/FppConstantsAc.hpp>

namespace Svc {

// A U32 atomic that falls back to a hidden lock would block the FATAL path, and would keep that lock in memory that
// survives a reset. std::atomic<U32> is unsigned int, which ATOMIC_INT_LOCK_FREE describes; 2 means always lock-free.
static_assert(ATOMIC_INT_LOCK_FREE == 2, "EmgFatalLog needs a lock-free 32-bit atomic");
static_assert(sizeof(std::atomic<U32>) == sizeof(U32), "the counter must be just the U32, with no hidden state");

//! A ring of FATAL ids that any thread may add to without a lock
//!
//! The FATAL path may run on any thread, including one that is already failing, so it cannot wait on a mutex and
//! should not share a CRC with state that EMG's own thread updates. A writer claims a slot with one atomic increment
//! and fills it. Each slot carries its own sequence number and check word, so a slot that was torn by a reset, or
//! overwritten since, is recognized and skipped instead of trusted.
//!
//! Only EMG's own thread reads the log and advances `consumed`, so reading never races with a writer for a slot it
//! has not been handed.
struct EmgFatalLog {
    enum : U32 {
        MAGIC = 0x45464C47U,  //!< Identifies memory that holds an EmgFatalLog: "EFLG"
        VERSION = 1U,         //!< Changed whenever the layout or meaning of a field changes
        CHECK_KEY = 0x5A3C96A5U
    };

    //! One saved FATAL; valid only if check matches the other two fields
    struct Slot {
        U32 seq;    //!< position of this FATAL in the order received
        U32 id;     //!< FATAL event id
        U32 check;  //!< seq ^ id ^ CHECK_KEY, written last
    };

    U32 magic;                                 //!< MAGIC
    U32 version;                               //!< VERSION
    std::atomic<U32> head;                     //!< FATALs received, so the next one takes slot head % capacity
    U32 consumed;                              //!< FATALs already reported; written only by EMG's thread
    Slot slots[Svc::EmgCfg::MAX_FATALS_SAVED];  //!< the newest FATALs, a ring

    //! Empty the log and make it valid
    void initialize();

    //! True if magic and version are correct
    bool isValid() const;

    //! Record a FATAL; safe from any thread and never blocks
    void add(U32 id);

    //! Copy out the unreported FATALs, oldest first, and mark them reported
    //!
    //! Slots that are torn or have been overwritten are skipped. Call only from EMG's own thread.
    //! \param ids  receives the ids, room for MAX_FATALS_SAVED
    //! \return the number of ids copied
    U32 drain(U32* ids);
};

//! Everything Svc::Emg keeps in the one allocation of memory that survives a reset
//!
//! The two parts are validated separately, so damage to one does not discard the other.
struct EmgPersistentBlock {
    EmgPersistentState state;
    EmgFatalLog fatals;
};

}  // namespace Svc

#endif
