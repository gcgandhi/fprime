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
    Os::ScopeLock lock(this->m_lock);
    // The count bounds every access below, and memory can change after construction
    FW_ASSERT(this->m_count <= static_cast<FwSizeType>(Svc::EmgCfg::MAX_EVENTS),
              static_cast<FwAssertArgType>(this->m_count));
    EmgEventAddResult result = EmgEventAddResult::RECORDED;
    if (this->m_count == static_cast<FwSizeType>(Svc::EmgCfg::MAX_EVENTS)) {
        cleared = this->m_count;
        this->m_count = 0;
        this->m_overflows++;
        result = EmgEventAddResult::RECORDED_CLEARED;
    }
    FW_ASSERT(this->m_count < static_cast<FwSizeType>(Svc::EmgCfg::MAX_EVENTS),
              static_cast<FwAssertArgType>(this->m_count));
    Entry& entry = this->m_entries[this->m_count];
    entry.id = id;
    entry.time = time;
    entry.argSize = stored;
    entry.argSizeInPacket = argSizeInPacket;
    if (stored > 0) {
        FW_ASSERT(stored <= sizeof(entry.args), static_cast<FwAssertArgType>(stored));
        (void)::memcpy(entry.args, args, static_cast<size_t>(stored));
    }
    this->m_count++;
    this->m_totalAdded++;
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
    Os::ScopeLock lock(this->m_lock);
    FW_ASSERT(this->m_count <= static_cast<FwSizeType>(Svc::EmgCfg::MAX_EVENTS),
              static_cast<FwAssertArgType>(this->m_count));
    FwSizeType matches = 0;
    for (FwSizeType i = 0; i < this->m_count; i++) {
        if (this->m_entries[i].id == id) {
            matches++;
        }
    }
    return matches;
}

bool EmgEventHistory::find(FwEventIdType id, const U8* expected, FwSizeType expectedSize) const {
    FW_ASSERT((expected != nullptr) || (expectedSize == 0));
    Os::ScopeLock lock(this->m_lock);
    FW_ASSERT(this->m_count <= static_cast<FwSizeType>(Svc::EmgCfg::MAX_EVENTS),
              static_cast<FwAssertArgType>(this->m_count));
    // Newest first, so a test that clears nothing still sees the latest occurrence
    for (FwSizeType i = this->m_count; i > 0; i--) {
        const Entry& entry = this->m_entries[i - 1];
        if (entry.id != id) {
            continue;
        }
        // Arguments beyond what was stored cannot be compared, so a longer expectation never matches
        if (expectedSize > entry.argSize) {
            continue;
        }
        FW_ASSERT(entry.argSize <= sizeof(entry.args), static_cast<FwAssertArgType>(entry.argSize));
        if ((expectedSize == 0) || (::memcmp(entry.args, expected, static_cast<size_t>(expectedSize)) == 0)) {
            return true;
        }
    }
    return false;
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
