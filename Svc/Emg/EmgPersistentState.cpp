// ======================================================================
// \title  EmgPersistentState.cpp
// \brief  State that Svc::Emg keeps across a warm reset
// ======================================================================

#include <Svc/Emg/EmgPersistentState.hpp>
#include <Fw/Types/Assert.hpp>
#include <Utils/Hash/Hash.hpp>
#include <cstddef>
#include <cstring>

namespace Svc {

void EmgPersistentState::initialize() {
    (void)::memset(this, 0, sizeof(*this));
    this->magic = MAGIC;
    this->version = VERSION;
    // Run from the first control file line until told otherwise
    this->nextSuiteLine = 1U;
    this->nextTestNum = NO_TEST;
    this->updateCrc();
}

void EmgPersistentState::clearRunCounts() {
    (void)::memset(this->checksExecuted, 0, sizeof(this->checksExecuted));
    (void)::memset(this->checksFailed, 0, sizeof(this->checksFailed));
    this->testsRun = 0U;
    this->testsPassed = 0U;
    this->testsFailed = 0U;
}

U32 EmgPersistentState::totalFailed() const {
    U32 total = 0U;
    for (FwSizeType i = 0; i < EMG_CHECK_CATEGORY_COUNT; i++) {
        total += this->checksFailed[i];
    }
    return total;
}

U32 EmgPersistentState::totalExecuted() const {
    U32 total = 0U;
    for (FwSizeType i = 0; i < EMG_CHECK_CATEGORY_COUNT; i++) {
        total += this->checksExecuted[i];
    }
    return total;
}

U32 EmgPersistentState::computeCrc() const {
    // The CRC field is first, so everything after it is one contiguous region
    constexpr FwSizeType covered = sizeof(EmgPersistentState) - sizeof(U32);
    static_assert(offsetof(EmgPersistentState, crc) == 0, "crc must be the first field");
    static_assert(offsetof(EmgPersistentState, magic) == sizeof(U32), "covered region must start after crc");
    Utils::HashBuffer buffer;
    // The cast reads the object representation as bytes, which is always permitted for a standard-layout type
    Utils::Hash::hash(reinterpret_cast<const U8*>(this) + sizeof(U32), covered, buffer);
    return buffer.asBigEndianU32();
}

void EmgPersistentState::updateCrc() {
    this->crc = this->computeCrc();
}

bool EmgPersistentState::isIntact() const {
    return (this->magic == MAGIC) && (this->version == VERSION) && (this->crc == this->computeCrc());
}

bool EmgPersistentState::isInRange() const {
    bool ok = (this->numFatals <= static_cast<U32>(Svc::EmgCfg::MAX_FATALS_SAVED)) &&
              (this->fatalTail < static_cast<U32>(Svc::EmgCfg::MAX_FATALS_SAVED)) &&
              (this->verbosity <= MAX_VERBOSITY) && (this->resetExpected <= 1U) && (this->runInProgress <= 1U) &&
              (this->autoStart <= 1U) && (this->logEnabled <= 1U);
    return ok;
}

}  // namespace Svc
