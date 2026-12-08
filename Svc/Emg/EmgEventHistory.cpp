// ======================================================================
// \title  EmgEventHistory.cpp
// \brief  Fixed-size history of the events Svc::Emg has seen
// ======================================================================

#include <Fw/Log/LogPacket.hpp>
#include <Fw/Types/Assert.hpp>
#include <Svc/Emg/EmgEventHistory.hpp>
#include <cstring>

namespace Svc {

EmgEventHistory::EmgEventHistory() : m_count(0), m_totalAdded(0), m_overflows(0), m_entries(), m_lock() {}

EmgEventAddResult EmgEventHistory::add(const U8* data, FwSizeType size, FwSizeType& cleared) {
    FW_ASSERT(data != nullptr);
    cleared = 0;

    // Decode outside the lock: it touches only local storage
    Fw::LogPacket packet;
    Fw::ExternalSerializeBuffer buffer(const_cast<U8*>(data), static_cast<Fw::Serializable::SizeType>(size));
    // The buffer is only read; const is dropped because the buffer type has no read-only constructor.
    // The capacity equals size, so marking all of it valid cannot fail.
    const Fw::SerializeStatus setStatus = buffer.setBuffLen(static_cast<Fw::Serializable::SizeType>(size));
    FW_ASSERT(setStatus == Fw::FW_SERIALIZE_OK, static_cast<FwAssertArgType>(setStatus));
    // The packet descriptor is the first field; LogPacket::deserializeFrom does not check it
    FwPacketDescriptorType descriptor = 0;
    if (buffer.deserializeTo(descriptor) != Fw::FW_SERIALIZE_OK) {
        return EmgEventAddResult::UNDECODABLE;
    }
    if (descriptor != static_cast<FwPacketDescriptorType>(ComCfg::Apid::FW_PACKET_LOG)) {
        return EmgEventAddResult::NOT_AN_EVENT;
    }
    buffer.resetDeser();
    if (packet.deserializeFrom(buffer) != Fw::FW_SERIALIZE_OK) {
        return EmgEventAddResult::UNDECODABLE;
    }

    Fw::LogBuffer& args = packet.getLogBuffer();
    const FwSizeType argSize = static_cast<FwSizeType>(args.getSize());
    const FwSizeType stored = (argSize < static_cast<FwSizeType>(Svc::EmgCfg::MAX_EVENT_ARG_BYTES))
                                  ? argSize
                                  : static_cast<FwSizeType>(Svc::EmgCfg::MAX_EVENT_ARG_BYTES);

    return this->store(packet.getId(), packet.getTimeTag(), args.getBuffAddr(), stored, argSize, cleared);
}

EmgEventAddResult EmgEventHistory::addSynthetic(FwEventIdType id, const Fw::Time& time, FwSizeType& cleared) {
    cleared = 0;
    return this->store(id, time, nullptr, 0, 0, cleared);
}

EmgEventAddResult EmgEventHistory::store(FwEventIdType id,
                                         const Fw::Time& time,
                                         const U8* args,
                                         FwSizeType stored,
                                         FwSizeType argSizeInPacket,
                                         FwSizeType& cleared) {
    FW_ASSERT((args != nullptr) || (stored == 0));
    FW_ASSERT(stored <= sizeof(this->m_entries[0].args), static_cast<FwAssertArgType>(stored));
    static_assert(Svc::EmgCfg::MAX_EVENTS > 0, "a cleared history must have room for the new event");
    EmgEventAddResult result = EmgEventAddResult::RECORDED;
    FwSizeType observedCount = 0;
    bool sound = false;
    {
        Os::ScopeLock lock(this->m_lock);
        // The count bounds every access below, and memory can change after construction. It is checked under the
        // lock but asserted after it: an assert is a FATAL, which may reach eventPktIn on this thread and wait on
        // the lock still held here.
        observedCount = this->m_count;
        sound = (observedCount <= static_cast<FwSizeType>(Svc::EmgCfg::MAX_EVENTS));
        if (sound) {
            if (this->m_count == static_cast<FwSizeType>(Svc::EmgCfg::MAX_EVENTS)) {
                cleared = this->m_count;
                this->m_count = 0;
                this->m_overflows++;
                result = EmgEventAddResult::RECORDED_CLEARED;
            }
            Entry& entry = this->m_entries[this->m_count];
            entry.id = id;
            entry.time = time;
            entry.argSize = stored;
            entry.argSizeInPacket = argSizeInPacket;
            if (stored > 0) {
                (void)::memcpy(entry.args, args, static_cast<size_t>(stored));
            }
            this->m_count++;
            this->m_totalAdded++;
        }
    }
    FW_ASSERT(sound, static_cast<FwAssertArgType>(observedCount));
    return result;
}

void EmgEventHistory::clear() {
    Os::ScopeLock lock(this->m_lock);
    this->m_count = 0;
}

FwSizeType EmgEventHistory::count() const {
    Os::ScopeLock lock(this->m_lock);
    return this->m_count;
}

FwSizeType EmgEventHistory::countById(FwEventIdType id) const {
    FwSizeType matches = 0;
    FwSizeType observedCount = 0;
    bool sound = false;
    {
        Os::ScopeLock lock(this->m_lock);
        observedCount = this->m_count;
        sound = (observedCount <= static_cast<FwSizeType>(Svc::EmgCfg::MAX_EVENTS));
        for (FwSizeType i = 0; sound && (i < this->m_count); i++) {
            if (this->m_entries[i].id == id) {
                matches++;
            }
        }
    }
    // Asserted after the lock is released; see store()
    FW_ASSERT(sound, static_cast<FwAssertArgType>(observedCount));
    return matches;
}

bool EmgEventHistory::find(FwEventIdType id, const U8* expected, FwSizeType expectedSize) const {
    FW_ASSERT((expected != nullptr) || (expectedSize == 0));
    bool found = false;
    FwSizeType observedCount = 0;
    FwSizeType observedArgSize = 0;
    bool sound = false;
    {
        Os::ScopeLock lock(this->m_lock);
        observedCount = this->m_count;
        sound = (observedCount <= static_cast<FwSizeType>(Svc::EmgCfg::MAX_EVENTS));
        // Newest first, so a test that clears nothing still sees the latest occurrence
        for (FwSizeType i = sound ? this->m_count : 0; (i > 0) && !found && sound; i--) {
            const Entry& entry = this->m_entries[i - 1];
            if (entry.id != id) {
                continue;
            }
            // Arguments beyond what was stored cannot be compared, so a longer expectation never matches
            if (expectedSize > entry.argSize) {
                continue;
            }
            // The stored size bounds the comparison below
            if (entry.argSize > sizeof(entry.args)) {
                observedArgSize = entry.argSize;
                sound = false;
                break;
            }
            found = (expectedSize == 0) || (::memcmp(entry.args, expected, static_cast<size_t>(expectedSize)) == 0);
        }
    }
    // Asserted after the lock is released; see store()
    FW_ASSERT(sound, static_cast<FwAssertArgType>(observedCount), static_cast<FwAssertArgType>(observedArgSize));
    return found;
}

U32 EmgEventHistory::totalAdded() const {
    Os::ScopeLock lock(this->m_lock);
    return this->m_totalAdded;
}

U32 EmgEventHistory::overflows() const {
    Os::ScopeLock lock(this->m_lock);
    return this->m_overflows;
}

}  // namespace Svc
