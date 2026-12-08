// ======================================================================
// \title  EmgFatalLog.cpp
// \brief  FATAL ids that Svc::Emg keeps across a warm reset, written without a lock
// ======================================================================

#include <Fw/Types/Assert.hpp>
#include <Svc/Emg/EmgFatalLog.hpp>
#include <cstring>

namespace Svc {

namespace {

constexpr U32 CAPACITY = static_cast<U32>(Svc::EmgCfg::MAX_FATALS_SAVED);

U32 checkWord(U32 seq, U32 id) {
    return seq ^ id ^ static_cast<U32>(EmgFatalLog::CHECK_KEY);
}

}  // namespace

void EmgFatalLog::initialize() {
    this->magic = MAGIC;
    this->version = VERSION;
    this->head.store(0U);
    this->consumed = 0U;
    (void)::memset(this->slots, 0, sizeof(this->slots));
}

bool EmgFatalLog::isValid() const {
    return (this->magic == MAGIC) && (this->version == VERSION);
}

void EmgFatalLog::add(U32 id) {
    // fetch_add hands each concurrent caller a different slot, so no two writers fill the same one
    const U32 seq = this->head.fetch_add(1U);
    Slot& slot = this->slots[seq % CAPACITY];
    // The check goes last: a reset that lands in the middle leaves a slot that does not match its check
    slot.check = 0U;
    slot.seq = seq;
    slot.id = id;
    slot.check = checkWord(seq, id);
}

U32 EmgFatalLog::drain(U32* ids) {
    FW_ASSERT(ids != nullptr);
    const U32 received = this->head.load();
    // Unsigned arithmetic keeps this correct if the counter wraps. A consumed count past head, which only damaged
    // memory can produce, reads as everything pending and is bounded by the capacity below.
    U32 pending = received - this->consumed;
    if (pending > CAPACITY) {
        pending = CAPACITY;
    }
    U32 count = 0;
    for (U32 i = 0; i < pending; i++) {
        const U32 seq = received - pending + i;
        const Slot& slot = this->slots[seq % CAPACITY];
        // A slot that was overwritten, torn by a reset, or claimed but not yet filled does not match its position
        if ((slot.seq == seq) && (slot.check == checkWord(seq, slot.id))) {
            FW_ASSERT(count < CAPACITY, static_cast<FwAssertArgType>(count));
            ids[count] = slot.id;
            count++;
        }
    }
    this->consumed = received;
    return count;
}

}  // namespace Svc
