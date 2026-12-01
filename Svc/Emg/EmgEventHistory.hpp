// ======================================================================
// \title  EmgEventHistory.hpp
// \brief  Fixed-size history of the events Svc::Emg has seen
// ======================================================================

#ifndef Svc_EmgEventHistory_HPP
#define Svc_EmgEventHistory_HPP

#include <Fw/FPrimeBasicTypes.hpp>
#include <Fw/Time/Time.hpp>
#include <Fw/Types/Serializable.hpp>
#include <Os/Mutex.hpp>
#include <config/FppConstantsAc.hpp>

namespace Svc {

//! Outcome of adding a packet to the history
enum class EmgEventAddResult : U8 {
    RECORDED,           //!< stored
    RECORDED_CLEARED,   //!< stored after the history was full and was cleared
    NOT_AN_EVENT,       //!< the packet descriptor is not an event
    UNDECODABLE         //!< the packet is too short or malformed
};

//! A fixed-size, mutex-protected history of events
//!
//! Events arrive on the caller's thread (the thread that sends event packets) and are read by a test running on
//! EMG's own thread, so every access takes the lock. Storage is fixed at construction (CPP-1). When the history
//! is full it is cleared and the new event is stored first, so the most recent events are never lost.
class EmgEventHistory {
  public:
    //! One recorded event
    struct Entry {
        FwEventIdType id;                                    //!< event id
        Fw::Time time;                                       //!< time tag from the packet
        FwSizeType argSize;                                  //!< bytes of arguments stored
        FwSizeType argSizeInPacket;                          //!< bytes of arguments in the packet, before truncation
        U8 args[Svc::EmgCfg::MAX_EVENT_ARG_BYTES];           //!< serialized arguments, possibly truncated
    };

    EmgEventHistory();

    EmgEventHistory(const EmgEventHistory&) = delete;
    EmgEventHistory& operator=(const EmgEventHistory&) = delete;

    //! Decode a packet and record the event in it
    //!
    //! \param data    the packet bytes
    //! \param size    number of valid bytes in data
    //! \param cleared set to the number of events discarded when the history was full, otherwise 0
    EmgEventAddResult add(const U8* data, FwSizeType size, FwSizeType& cleared);

    //! Remove every event
    void clear();

    //! Number of events currently stored
    FwSizeType count() const;

    //! Number of events stored with the given id
    FwSizeType countById(FwEventIdType id) const;

    //! Find the newest event with the given id whose leading arguments equal expected
    //!
    //! \param expected      serialized expected argument bytes, may be null if expectedSize is 0
    //! \param expectedSize  number of bytes that must match from the start of the stored arguments
    //! \return true if one was found
    bool find(FwEventIdType id, const U8* expected, FwSizeType expectedSize) const;

    //! Number of events added since construction, including those since discarded
    U32 totalAdded() const;

    //! Number of times the history filled and was cleared
    U32 overflows() const;

  private:
    //! Number of valid entries, oldest first from index 0, at most MAX_EVENTS
    FwSizeType m_count;
    U32 m_totalAdded;
    U32 m_overflows;
    Entry m_entries[Svc::EmgCfg::MAX_EVENTS];
    mutable Os::Mutex m_lock;
};

}  // namespace Svc

#endif
