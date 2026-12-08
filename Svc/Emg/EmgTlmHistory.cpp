// ======================================================================
// \title  EmgTlmHistory.cpp
// \brief  Fixed-size history of the telemetry samples Svc::Emg has seen
// ======================================================================

#include <Fw/Types/Assert.hpp>
#include <Svc/Emg/EmgTlmHistory.hpp>
#include <cstring>

namespace Svc {

namespace {
constexpr FwSizeType CAPACITY = static_cast<FwSizeType>(Svc::EmgCfg::MAX_TLM_SAMPLES);
constexpr FwSizeType MAX_BYTES = static_cast<FwSizeType>(Svc::EmgCfg::MAX_TLM_SAMPLE_BYTES);
}  // namespace

EmgTlmHistory::EmgTlmHistory() : m_head(0), m_count(0), m_samples(), m_lock() {}

void EmgTlmHistory::add(FwChanIdType id, const Fw::Time& time, const U8* data, FwSizeType size) {
    FW_ASSERT((data != nullptr) || (size == 0));
    static_assert(MAX_BYTES <= sizeof(Sample::bytes), "a truncated sample must fit its buffer");
    FwSizeType observedHead = 0;
    FwSizeType observedCount = 0;
    bool sound = false;
    {
        Os::ScopeLock lock(this->m_lock);
        // The head and count index the ring, and memory can change after construction. They are checked under the
        // lock but asserted after it: an assert is a FATAL, which may reach tlmTapIn on this thread and wait on the
        // lock still held here.
        observedHead = this->m_head;
        observedCount = this->m_count;
        sound = (observedHead < CAPACITY) && (observedCount <= CAPACITY);
        if (sound) {
            FwSizeType slot = 0;
            if (this->m_count < CAPACITY) {
                slot = (this->m_head + this->m_count) % CAPACITY;
                this->m_count++;
            } else {
                // Full: reuse the oldest slot and make the next-oldest the new head
                slot = this->m_head;
                this->m_head = (this->m_head + 1) % CAPACITY;
            }
            Sample& sample = this->m_samples[slot];
            sample.id = id;
            sample.time = time;
            sample.size = size;
            sample.truncated = size > MAX_BYTES;
            const FwSizeType stored = sample.truncated ? MAX_BYTES : size;
            if (stored > 0) {
                (void)::memcpy(sample.bytes, data, static_cast<size_t>(stored));
            }
        }
    }
    FW_ASSERT(sound, static_cast<FwAssertArgType>(observedHead), static_cast<FwAssertArgType>(observedCount));
}

void EmgTlmHistory::clear() {
    Os::ScopeLock lock(this->m_lock);
    this->m_head = 0;
    this->m_count = 0;
}

FwSizeType EmgTlmHistory::count() const {
    Os::ScopeLock lock(this->m_lock);
    return this->m_count;
}

bool EmgTlmHistory::get(FwSizeType index, Sample& sample) const {
    bool present = false;
    FwSizeType observedHead = 0;
    FwSizeType observedCount = 0;
    bool sound = false;
    {
        Os::ScopeLock lock(this->m_lock);
        observedHead = this->m_head;
        observedCount = this->m_count;
        sound = (observedHead < CAPACITY) && (observedCount <= CAPACITY);
        if (sound && (index < this->m_count)) {
            sample = this->m_samples[(this->m_head + index) % CAPACITY];
            present = true;
        }
    }
    // Asserted after the lock is released; see add()
    FW_ASSERT(sound, static_cast<FwAssertArgType>(observedHead), static_cast<FwAssertArgType>(observedCount));
    return present;
}

}  // namespace Svc
