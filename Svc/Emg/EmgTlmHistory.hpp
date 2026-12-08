// ======================================================================
// \title  EmgTlmHistory.hpp
// \brief  Fixed-size history of the telemetry samples Svc::Emg has seen
// ======================================================================

#ifndef Svc_EmgTlmHistory_HPP
#define Svc_EmgTlmHistory_HPP

#include <Fw/FPrimeBasicTypes.hpp>
#include <Fw/Time/Time.hpp>
#include <Os/Mutex.hpp>
#include <config/FppConstantsAc.hpp>

namespace Svc {

//! A fixed-size, mutex-protected ring of the most recent telemetry samples
//!
//! Samples arrive on the sender's thread and are read by a test on EMG's thread. When full, the oldest sample is
//! overwritten, since telemetry is frequent and the most recent samples are the ones a test wants.
class EmgTlmHistory {
    friend class EmgTester;  // a test corrupts the head and count to see the checks catch them

  public:
    //! One recorded sample
    struct Sample {
        FwChanIdType id;                              //!< channel id
        Fw::Time time;                                //!< time tag sent with the value
        FwSizeType size;                              //!< serialized size of the value as sent
        bool truncated;                               //!< the value was longer than MAX_TLM_SAMPLE_BYTES
        U8 bytes[Svc::EmgCfg::MAX_TLM_SAMPLE_BYTES];  //!< serialized value; only the first size bytes are valid
    };

    EmgTlmHistory();

    EmgTlmHistory(const EmgTlmHistory&) = delete;
    EmgTlmHistory& operator=(const EmgTlmHistory&) = delete;

    //! Record a sample, overwriting the oldest if the history is full
    void add(FwChanIdType id, const Fw::Time& time, const U8* data, FwSizeType size);

    //! Remove every sample
    void clear();

    //! Number of samples stored
    FwSizeType count() const;

    //! Copy out the sample at index, where 0 is the oldest
    //! \return false if index is not below count()
    bool get(FwSizeType index, Sample& sample) const;

  private:
    FwSizeType m_head;   //!< index of the oldest sample
    FwSizeType m_count;  //!< samples stored, at most MAX_TLM_SAMPLES
    Sample m_samples[Svc::EmgCfg::MAX_TLM_SAMPLES];
    mutable Os::Mutex m_lock;
};

}  // namespace Svc

#endif
