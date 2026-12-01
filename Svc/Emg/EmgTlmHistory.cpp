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
    Os::ScopeLock lock(this->m_lock);
    // The head and count index the ring, and memory can change after construction
    FW_ASSERT(this->m_head < CAPACITY, static_cast<FwAssertArgType>(this->m_head));
    FW_ASSERT(this->m_count <= CAPACITY, static_cast<FwAssertArgType>(this->m_count));
    FwSizeType slot = 0;
    if (this->m_count < CAPACITY) {
        slot = (this->m_head + this->m_count) % CAPACITY;
        this->m_count++;
    } else {
        // Full: reuse the oldest slot and make the next-oldest the new head
        slot = this->m_head;
        this->m_head = (this->m_head + 1) % CAPACITY;
    }
    FW_ASSERT(slot < CAPACITY, static_cast<FwAssertArgType>(slot));
    Sample& sample = this->m_samples[slot];
    sample.id = id;
    sample.time = time;
    sample.size = size;
    sample.truncated = size > MAX_BYTES;
    const FwSizeType stored = sample.truncated ? MAX_BYTES : size;
    if (stored > 0) {
        FW_ASSERT(stored <= sizeof(sample.bytes), static_cast<FwAssertArgType>(stored));
        (void)::memcpy(sample.bytes, data, static_cast<size_t>(stored));
    }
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
    Os::ScopeLock lock(this->m_lock);
    FW_ASSERT(this->m_head < CAPACITY, static_cast<FwAssertArgType>(this->m_head));
    FW_ASSERT(this->m_count <= CAPACITY, static_cast<FwAssertArgType>(this->m_count));
    if (index >= this->m_count) {
        return false;
    }
    sample = this->m_samples[(this->m_head + index) % CAPACITY];
    return true;
}

}  // namespace Svc
