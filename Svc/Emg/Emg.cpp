// ======================================================================
// \title  Emg.cpp
// \brief  Onboard integration-test harness component
// ======================================================================

#include <Fw/Types/Assert.hpp>
#include <Svc/Emg/Emg.hpp>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace Svc {

// ----------------------------------------------------------------------
// Construction, initialization, and destruction
// ----------------------------------------------------------------------

Emg::Emg(const char* const compName)
    : EmgComponentBase(compName),
      m_memId(0),
      m_allocator(nullptr),
      m_state(nullptr),
      m_stateSize(0),
      m_runnerState(Emg_RunnerState::IDLE),
      m_history(),
      m_cmdTracker(),
      m_nextContext(1),
      m_tlmHistory(),
      m_stateLock(),
      m_controlFile(),
      m_log(),
      m_logDirectory(),
      m_runner(),
      m_dpDirectory(),
      m_dpReader(),
      m_dpOffset(0),
      m_waitTicks(0),
      m_suiteName(),
      m_suiteTestsRun(0),
      m_suiteTestsFailed(0),
      m_resetAccounted(false),
      m_autoStartTried(false),
      m_keepHistoryOnce(false),
      m_stopLock(),
      m_stopRequested(false) {}

Emg::~Emg() {
    // cleanup() must have returned the memory; a leak here is a programming error
    FW_ASSERT(this->m_state == nullptr);
}

void Emg::configure(FwEnumStoreType memId, Fw::MemAllocator& allocator) {
    FW_ASSERT(this->m_state == nullptr);
    this->m_memId = memId;
    this->m_allocator = &allocator;
    // Configuring starts a boot: nothing from before it, other than the persistent state, carries over
    this->m_runnerState = Emg_RunnerState::IDLE;
    this->m_waitTicks = 0;
    this->m_resetAccounted = false;
    this->m_autoStartTried = false;
    this->m_keepHistoryOnce = false;
    this->m_suiteName[0] = '\0';
    this->m_suiteTestsRun = 0;
    this->m_suiteTestsFailed = 0;
    {
        Os::ScopeLock lock(this->m_stopLock);
        this->m_stopRequested = false;
    }
    this->m_history.clear();
    this->m_tlmHistory.clear();
    this->m_cmdTracker.disarm();
    this->m_dpReader.close();
    this->m_dpOffset = 0;
    this->m_log.close();

    bool recoverable = false;
    FwSizeType size = sizeof(EmgPersistentState);
    void* const memory = allocator.allocate(memId, size, recoverable);
    FW_ASSERT(memory != nullptr);
    FW_ASSERT(size >= sizeof(EmgPersistentState), static_cast<FwAssertArgType>(size));
    this->m_stateSize = size;
    // The allocator returns memory aligned for any object, and the state is a standard-layout type of fixed-width
    // fields whose bytes are validated before use
    this->m_state = static_cast<EmgPersistentState*>(memory);

    // Recoverable memory may hold anything after a reset, so it is trusted only when it is also intact and usable
    const bool resume = recoverable && this->m_state->isIntact() && this->m_state->isInRange();
    if (!resume) {
        this->m_state->initialize();
        this->log_ACTIVITY_HI_PersistentStateInitialized(recoverable);
    } else {
        this->reportSavedFatals();
    }
}

void Emg::cleanup() {
    this->m_runner.unloadSuite();
    this->m_dpReader.close();
    this->m_log.close();
    if (this->m_state != nullptr) {
        FW_ASSERT(this->m_allocator != nullptr);
        this->m_allocator->deallocate(this->m_memId, this->m_state);
        this->m_state = nullptr;
        this->m_stateSize = 0;
    }
}

bool Emg::configureRunner(const char* controlFilePath, const char* suiteDirectory, EmgSuiteLoader& loader) {
    FW_ASSERT(controlFilePath != nullptr);
    FW_ASSERT(suiteDirectory != nullptr);
    if (!this->m_controlFile.setPath(controlFilePath)) {
        return false;
    }
    return this->m_runner.configure(this->m_controlFile, loader, suiteDirectory);
}

bool Emg::configureLog(const char* directory) {
    FW_ASSERT(directory != nullptr);
    this->m_logDirectory[0] = '\0';
    const FwSizeType length = ::strnlen(directory, sizeof(this->m_logDirectory));
    // A directory that does not fit would be cut short and name another place, so it is refused
    if (length >= sizeof(this->m_logDirectory)) {
        return false;
    }
    (void)::memcpy(this->m_logDirectory, directory, length);
    this->m_logDirectory[length] = '\0';
    return true;
}

void Emg::logLine(const char* text) {
    FW_ASSERT(text != nullptr);
    this->logWrite(0, text);
}

bool Emg::configureDataProducts(const char* directory) {
    FW_ASSERT(directory != nullptr);
    this->m_dpDirectory[0] = '\0';
    const FwSizeType length = ::strnlen(directory, sizeof(this->m_dpDirectory));
    // A directory that does not fit would be cut short and name another place, so it is refused
    if (length >= sizeof(this->m_dpDirectory)) {
        return false;
    }
    (void)::memcpy(this->m_dpDirectory, directory, static_cast<size_t>(length));
    this->m_dpDirectory[length] = '\0';
    return true;
}

void Emg::setResetExpected(bool expected) {
    Os::ScopeLock lock(this->m_stateLock);
    EmgPersistentState& persistent = this->state();
    persistent.resetExpected = expected ? 1U : 0U;
    // Written through to memory before returning: a test that calls this then resets must find it afterwards
    persistent.updateCrc();
}

bool Emg::sendCmdPacked(FwOpcodeType opcode,
                        Fw::CmdResponse expected,
                        U32 timeoutMs,
                        U32 line,
                        Fw::CmdArgBuffer& arguments,
                        bool packed) {
    const U32 reportedOpcode = static_cast<U32>(opcode);
    if (!this->isConnected_cmdOut_OutputPort(0)) {
        this->log_WARNING_LO_CommandNotSent(reportedOpcode, Emg_CommandSendError::NOT_CONNECTED);
        this->recordCheck(Emg_CheckCategory::COMMAND, false, opcode, line);
        return false;
    }
    Fw::ComBuffer packet;
    bool built = packed;
    // A command packet is the packet descriptor, the opcode, then the arguments with no length in front of them
    built = built && (packet.serializeFrom(static_cast<FwPacketDescriptorType>(Fw::ComPacketType::FW_PACKET_COMMAND)) ==
                      Fw::FW_SERIALIZE_OK);
    built = built && (packet.serializeFrom(opcode) == Fw::FW_SERIALIZE_OK);
    built = built && (packet.serializeFrom(arguments.getBuffAddr(), arguments.getSize(),
                                           Fw::Serialization::OMIT_LENGTH) == Fw::FW_SERIALIZE_OK);
    if (!built) {
        this->log_WARNING_LO_CommandNotSent(reportedOpcode, Emg_CommandSendError::TOO_LARGE);
        this->recordCheck(Emg_CheckCategory::COMMAND, false, opcode, line);
        return false;
    }

    // A fresh context for each send, so an answer that arrives late for an earlier command can never be taken for
    // this one. Zero is skipped as the value most likely to be a default.
    const U32 context = this->m_nextContext;
    this->m_nextContext = (this->m_nextContext == 0xFFFFFFFFU) ? 1U : (this->m_nextContext + 1U);
    this->m_cmdTracker.arm(context, opcode);
    this->cmdOut_out(0, packet, context);

    EmgWait wait(timeoutMs);
    Fw::CmdResponse actual = Fw::CmdResponse::OK;
    bool answered = this->m_cmdTracker.take(actual);
    for (U32 poll = 0; (poll < wait.maxPolls()) && !answered && !wait.expired(); poll++) {
        wait.pause();
        answered = this->m_cmdTracker.take(actual);
    }
    this->m_cmdTracker.disarm();

    bool passed = false;
    if (!answered) {
        this->log_WARNING_LO_CommandTimedOut(reportedOpcode, timeoutMs);
    } else if (actual != expected) {
        this->log_WARNING_LO_CommandResponseUnexpected(reportedOpcode, expected, actual);
    } else {
        passed = true;
    }
    this->recordCheck(Emg_CheckCategory::COMMAND, passed, opcode, line);
    return passed;
}

bool Emg::requestReset(U32 line) {
    if (!this->isConnected_resetRequest_OutputPort(0)) {
        // Nothing can reset the system, so a declaration would only excuse a later reset that was not asked for
        this->log_WARNING_HI_ResetNotConnected();
        this->recordCheck(Emg_CheckCategory::RESET, false, 0U, line);
        return false;
    }
    // Saved before the request: the reset may happen inside resetRequest_out and nothing after it is certain to run
    // A request that goes out is not a check: the reset it causes is counted when the run resumes
    this->setResetExpected(true);
    this->log_ACTIVITY_HI_ResetRequested();
    this->logf(0, "reset requested");
    this->resetRequest_out(0);
    return true;
}

// ----------------------------------------------------------------------
// Test API: data products
// ----------------------------------------------------------------------

Emg_DpProblem Emg::dpProblem(EmgDpStatus status) {
    switch (status) {
        case EmgDpStatus::NOT_FOUND:
            return Emg_DpProblem::NOT_FOUND;
        case EmgDpStatus::TOO_MANY_FILES:
            return Emg_DpProblem::TOO_MANY_FILES;
        case EmgDpStatus::DIRECTORY_ERROR:
            return Emg_DpProblem::DIRECTORY_ERROR;
        case EmgDpStatus::OPEN_FAILED:
            return Emg_DpProblem::OPEN_FAILED;
        case EmgDpStatus::SHORT_FILE:
            return Emg_DpProblem::SHORT_FILE;
        case EmgDpStatus::TOO_LARGE:
            return Emg_DpProblem::TOO_LARGE;
        case EmgDpStatus::BAD_HEADER_HASH:
            return Emg_DpProblem::BAD_HEADER_HASH;
        case EmgDpStatus::BAD_HEADER:
            return Emg_DpProblem::BAD_HEADER;
        case EmgDpStatus::NAME_MISMATCH:
            return Emg_DpProblem::NAME_MISMATCH;
        case EmgDpStatus::BAD_DATA_HASH:
            return Emg_DpProblem::BAD_DATA_HASH;
        case EmgDpStatus::PAST_END:
            return Emg_DpProblem::PAST_END;
        case EmgDpStatus::READ_FAILED:
        case EmgDpStatus::OK:
        default:
            // OK is never reported; anything else unnamed is a failed read
            return Emg_DpProblem::READ_FAILED;
    }
}

Fw::Time Emg::dpNow() {
    return this->getTime();
}

bool Emg::dpFail(Emg_DpProblem problem, U32 line) {
    const U32 id = this->m_dpReader.isOpen() ? static_cast<U32>(this->m_dpReader.id()) : 0U;
    this->reportDpCheckFailed(id, problem, static_cast<U32>(this->m_dpOffset));
    this->recordCheck(Emg_CheckCategory::DATA_PRODUCT, false, id, line);
    // Later checks must not read from a position the failed check left unknown
    this->dpClose();
    return false;
}

bool Emg::dpResult(EmgDpStatus status, bool passed, U32 line) {
    if (passed) {
        const U32 id = static_cast<U32>(this->m_dpReader.id());
        this->recordCheck(Emg_CheckCategory::DATA_PRODUCT, true, id, line);
        return true;
    }
    if (status != EmgDpStatus::OK) {
        return this->dpFail(dpProblem(status), line);
    }
    return this->dpFail(Emg_DpProblem::VALUE_MISMATCH, line);
}

void Emg::dpClose() {
    this->m_dpReader.close();
    this->m_dpOffset = 0;
}

bool Emg::verifyDpExists(FwDpIdType id, const Fw::Time& notBefore, U32 timeoutMs, U32 line) {
    this->dpClose();
    if (this->m_dpDirectory[0] == '\0') {
        this->reportDpCheckFailed(static_cast<U32>(id), Emg_DpProblem::NOT_CONFIGURED, 0U);
        this->recordCheck(Emg_CheckCategory::DATA_PRODUCT, false, id, line);
        return false;
    }
    EmgWait wait(timeoutMs);
    EmgDpFile file;
    EmgDpStatus status = emgFindDataProduct(this->m_dpDirectory, id, notBefore, file);
    // Bounded by count as well as by time, so a pause that returns early cannot spin forever. Only "not there yet" is
    // worth waiting for: a directory that cannot be read or holds too many files will not change in a test's time.
    for (U32 poll = 0; (poll < wait.maxPolls()) && (status == EmgDpStatus::NOT_FOUND) && !wait.expired(); poll++) {
        wait.pause();
        status = emgFindDataProduct(this->m_dpDirectory, id, notBefore, file);
    }
    if (status == EmgDpStatus::OK) {
        status = this->m_dpReader.open(file);
    }
    if (status != EmgDpStatus::OK) {
        this->reportDpCheckFailed(static_cast<U32>(id), dpProblem(status), 0U);
        this->recordCheck(Emg_CheckCategory::DATA_PRODUCT, false, id, line);
        this->dpClose();
        return false;
    }
    this->m_dpOffset = 0;
    this->recordCheck(Emg_CheckCategory::DATA_PRODUCT, true, id, line);
    return true;
}

bool Emg::verifyDpAbsent(FwDpIdType id, const Fw::Time& notBefore, U32 timeoutMs, U32 line) {
    this->dpClose();
    if (this->m_dpDirectory[0] == '\0') {
        this->reportDpCheckFailed(static_cast<U32>(id), Emg_DpProblem::NOT_CONFIGURED, 0U);
        this->recordCheck(Emg_CheckCategory::DATA_PRODUCT, false, id, line);
        return false;
    }
    // A product that appears at any point in the window fails the check, so the whole window is watched
    EmgWait wait(timeoutMs);
    EmgDpFile file;
    EmgDpStatus status = emgFindDataProduct(this->m_dpDirectory, id, notBefore, file);
    for (U32 poll = 0; (poll < wait.maxPolls()) && (status == EmgDpStatus::NOT_FOUND) && !wait.expired(); poll++) {
        wait.pause();
        status = emgFindDataProduct(this->m_dpDirectory, id, notBefore, file);
    }
    if (status == EmgDpStatus::NOT_FOUND) {
        this->recordCheck(Emg_CheckCategory::DATA_PRODUCT, true, id, line);
        return true;
    }
    // Found, or the directory could not be examined, which means absence cannot be shown
    // Found means a product was there that the test said would not be, which is reported as a value that was not
    // expected
    const Emg_DpProblem problem =
        (status == EmgDpStatus::OK) ? Emg_DpProblem(Emg_DpProblem::VALUE_MISMATCH) : dpProblem(status);
    this->reportDpCheckFailed(static_cast<U32>(id), problem, 0U);
    this->recordCheck(Emg_CheckCategory::DATA_PRODUCT, false, id, line);
    return false;
}

bool Emg::dpExpectPriority(U32 expected, U32 line) {
    if (!this->m_dpReader.isOpen()) {
        return this->dpFail(Emg_DpProblem::NOT_FOUND, line);
    }
    return this->dpResult(EmgDpStatus::OK, this->m_dpReader.priority() == expected, line);
}

bool Emg::dpExpectTime(const Fw::Time& expected, U32 line) {
    if (!this->m_dpReader.isOpen()) {
        return this->dpFail(Emg_DpProblem::NOT_FOUND, line);
    }
    const Fw::Time actual = this->m_dpReader.timeTag();
    return this->dpResult(
        EmgDpStatus::OK,
        (actual.getSeconds() == expected.getSeconds()) && (actual.getUSeconds() == expected.getUSeconds()), line);
}

bool Emg::dpExpectDataSize(FwSizeType expected, U32 line) {
    if (!this->m_dpReader.isOpen()) {
        return this->dpFail(Emg_DpProblem::NOT_FOUND, line);
    }
    return this->dpResult(EmgDpStatus::OK, this->m_dpReader.dataSize() == expected, line);
}

template <>
EmgDpStatus Emg::dpRead<U8>(U8& value) {
    if (!this->m_dpReader.isOpen()) {
        return EmgDpStatus::OPEN_FAILED;
    }
    const EmgDpStatus status = this->m_dpReader.readU8(value);
    this->m_dpOffset += (status == EmgDpStatus::OK) ? sizeof(U8) : 0;
    return status;
}

template <>
EmgDpStatus Emg::dpRead<U16>(U16& value) {
    if (!this->m_dpReader.isOpen()) {
        return EmgDpStatus::OPEN_FAILED;
    }
    const EmgDpStatus status = this->m_dpReader.readU16(value);
    this->m_dpOffset += (status == EmgDpStatus::OK) ? sizeof(U16) : 0;
    return status;
}

template <>
EmgDpStatus Emg::dpRead<U32>(U32& value) {
    if (!this->m_dpReader.isOpen()) {
        return EmgDpStatus::OPEN_FAILED;
    }
    const EmgDpStatus status = this->m_dpReader.readU32(value);
    this->m_dpOffset += (status == EmgDpStatus::OK) ? sizeof(U32) : 0;
    return status;
}

template <>
EmgDpStatus Emg::dpRead<U64>(U64& value) {
    if (!this->m_dpReader.isOpen()) {
        return EmgDpStatus::OPEN_FAILED;
    }
    const EmgDpStatus status = this->m_dpReader.readU64(value);
    this->m_dpOffset += (status == EmgDpStatus::OK) ? sizeof(U64) : 0;
    return status;
}

template <>
EmgDpStatus Emg::dpRead<F32>(F32& value) {
    if (!this->m_dpReader.isOpen()) {
        return EmgDpStatus::OPEN_FAILED;
    }
    const EmgDpStatus status = this->m_dpReader.readF32(value);
    this->m_dpOffset += (status == EmgDpStatus::OK) ? sizeof(F32) : 0;
    return status;
}

template <>
EmgDpStatus Emg::dpRead<F64>(F64& value) {
    if (!this->m_dpReader.isOpen()) {
        return EmgDpStatus::OPEN_FAILED;
    }
    const EmgDpStatus status = this->m_dpReader.readF64(value);
    this->m_dpOffset += (status == EmgDpStatus::OK) ? sizeof(F64) : 0;
    return status;
}

bool Emg::dpExpectBytes(const U8* expected, FwSizeType size, U32 line) {
    FW_ASSERT((expected != nullptr) || (size == 0));
    if (!this->m_dpReader.isOpen()) {
        return this->dpFail(Emg_DpProblem::NOT_FOUND, line);
    }
    // Compared a few bytes at a time, so a long expectation needs no buffer of its own
    FwSizeType compared = 0;
    bool same = true;
    while (compared < size) {
        U8 piece[16];
        const FwSizeType want = ((size - compared) < sizeof(piece)) ? (size - compared) : sizeof(piece);
        const EmgDpStatus status = this->m_dpReader.readBytes(piece, want);
        if (status != EmgDpStatus::OK) {
            return this->dpResult(status, false, line);
        }
        this->m_dpOffset += want;
        same = same && (::memcmp(piece, &expected[compared], static_cast<size_t>(want)) == 0);
        compared += want;
    }
    return this->dpResult(EmgDpStatus::OK, same, line);
}

bool Emg::dpExpectString(const char* expected, U32 line) {
    FW_ASSERT(expected != nullptr);
    // F Prime serializes a string as its length, in FwSizeStoreType, then the characters. That type is 8 bytes on a
    // platform whose FwSizeType is 64-bit, so it is read as the type and not as a U32.
    FwSizeStoreType length = 0;
    const EmgDpStatus lengthStatus = this->dpRead<FwSizeStoreType>(length);
    if (lengthStatus != EmgDpStatus::OK) {
        return this->dpResult(lengthStatus, false, line);
    }
    const FwSizeType expectedLength = ::strlen(expected);
    if (static_cast<FwSizeType>(length) != expectedLength) {
        // A different length cannot match; the characters are skipped so the position stays right for a later check
        const EmgDpStatus skipped = this->m_dpReader.skip(length);
        if (skipped == EmgDpStatus::OK) {
            this->m_dpOffset += length;
        }
        return this->dpResult(skipped, false, line);
    }
    // reinterpret_cast: char and U8 are the same size and char may alias any object, so reading the characters as bytes is
    // well defined
    return this->dpExpectBytes(reinterpret_cast<const U8*>(expected), expectedLength, line);
}

bool Emg::dpSkip(FwSizeType size, U32 line) {
    if (!this->m_dpReader.isOpen()) {
        return this->dpFail(Emg_DpProblem::NOT_FOUND, line);
    }
    const EmgDpStatus status = this->m_dpReader.skip(size);
    if (status == EmgDpStatus::OK) {
        this->m_dpOffset += size;
    }
    return this->dpResult(status, status == EmgDpStatus::OK, line);
}

bool Emg::dpEnd(U32 line) {
    if (!this->m_dpReader.isOpen()) {
        return this->dpFail(Emg_DpProblem::NOT_FOUND, line);
    }
    // All of the data must have been read or skipped, as the earlier verify calls required; anything left over is a
    // value the test did not account for
    if (this->m_dpReader.remaining() != 0U) {
        return this->dpFail(Emg_DpProblem::NOT_CONSUMED, line);
    }
    const EmgDpStatus status = this->m_dpReader.finish();
    const bool passed = (status == EmgDpStatus::OK);
    const U32 id = static_cast<U32>(this->m_dpReader.id());
    if (passed) {
        this->recordCheck(Emg_CheckCategory::DATA_PRODUCT, true, id, line);
        this->dpClose();
        return true;
    }
    return this->dpFail(dpProblem(status), line);
}

bool Emg::dpCheckWhole(U32 line) {
    if (!this->m_dpReader.isOpen()) {
        return this->dpFail(Emg_DpProblem::NOT_FOUND, line);
    }
    const EmgDpStatus status = this->m_dpReader.finish();
    if (status != EmgDpStatus::OK) {
        return this->dpFail(dpProblem(status), line);
    }
    this->recordCheck(Emg_CheckCategory::DATA_PRODUCT, true, static_cast<U32>(this->m_dpReader.id()), line);
    this->dpClose();
    return true;
}

// ----------------------------------------------------------------------
// Test API: general checks
// ----------------------------------------------------------------------

bool Emg::expectTrue(bool condition, U32 line) {
    this->recordCheck(Emg_CheckCategory::EXPECT, condition, 0U, line);
    return condition;
}

bool Emg::expectFalse(bool condition, U32 line) {
    this->recordCheck(Emg_CheckCategory::EXPECT, !condition, 0U, line);
    return !condition;
}

void Emg::wait(U32 durationMs) {
    EmgWait waiter(durationMs);
    for (U32 poll = 0; (poll < waiter.maxPolls()) && !waiter.expired(); poll++) {
        waiter.pause();
    }
}

void Emg::addErrors(U32 count) {
    const FwSizeType index = static_cast<FwSizeType>(Emg_CheckCategory::EXTERNAL);
    FW_ASSERT(index < EMG_CHECK_CATEGORY_COUNT, static_cast<FwAssertArgType>(index));
    Os::ScopeLock lock(this->m_stateLock);
    EmgPersistentState& persistent = this->state();
    // Saturating, so a test that adds a huge count cannot wrap the total back to a pass
    const U32 room = 0xFFFFFFFFU - persistent.checksFailed[index];
    persistent.checksFailed[index] += (count < room) ? count : room;
    const U32 executedRoom = 0xFFFFFFFFU - persistent.checksExecuted[index];
    persistent.checksExecuted[index] += (count < executedRoom) ? count : executedRoom;
    persistent.updateCrc();
}

// ----------------------------------------------------------------------
// Test API: event verification
// ----------------------------------------------------------------------

bool Emg::verifyEvent(FwEventIdType id, const U8* expected, FwSizeType expectedSize, U32 timeoutMs, U32 line) {
    const bool found = this->waitForEvent(id, expected, expectedSize, timeoutMs);
    this->recordCheck(Emg_CheckCategory::EVENT, found, id, line);
    return found;
}

bool Emg::verifyEventPacked(FwEventIdType id, Fw::LogBuffer& arguments, bool packed, U32 timeoutMs, U32 line) {
    if (!packed) {
        // The arguments do not fit in an event, so no event could carry them: the check fails without waiting
        this->recordCheck(Emg_CheckCategory::EVENT, false, id, line);
        return false;
    }
    return this->verifyEvent(id, arguments.getBuffAddr(), static_cast<FwSizeType>(arguments.getSize()), timeoutMs,
                             line);
}

bool Emg::verifyEventAbsent(FwEventIdType id, U32 timeoutMs, U32 line) {
    // Present at any point in the window fails the check; the window is the same bounded wait as for presence
    const bool seen = this->waitForEvent(id, nullptr, 0, timeoutMs);
    this->recordCheck(Emg_CheckCategory::EVENT, !seen, id, line);
    return !seen;
}

FwSizeType Emg::countEvents(FwEventIdType id) const {
    return this->m_history.countById(id);
}

void Emg::clearEvents() {
    this->m_history.clear();
}

void Emg::clearTlmSamples() {
    this->m_tlmHistory.clear();
}

// ----------------------------------------------------------------------
// Helpers
// ----------------------------------------------------------------------

EmgPersistentState& Emg::state() {
    FW_ASSERT(this->m_state != nullptr);
    // The stored counts and indices bound array accesses, and memory can change after the check in configure()
    FW_ASSERT(this->m_state->isInRange());
    return *this->m_state;
}

namespace {

//! The name of a generated enum value, for the log
template <typename E>
void enumName(const E& value, char* out, FwSizeType size) {
#if FW_SERIALIZABLE_TO_STRING
    Fw::String name;
    value.toString(name);
    // The generated text is "NAME (number)"; the log wants the name
    (void)::snprintf(out, static_cast<size_t>(size), "%s", name.toChar());
    char* const suffix = ::strstr(out, " (");
    if (suffix != nullptr) {
        *suffix = '\0';
    }
#else
    (void)::snprintf(out, static_cast<size_t>(size), "%u", static_cast<unsigned>(value.e));
#endif
}

}  // namespace

void Emg::logWrite(U8 level, const char* text) {
    // The common case, logging off, costs one test and takes no lock
    if (!this->m_log.isOpen()) {
        return;
    }
    U32 verbosity = 0;
    {
        Os::ScopeLock lock(this->m_stateLock);
        verbosity = this->state().verbosity;
    }
    if (level > verbosity) {
        return;
    }
    const EmgLogStatus status = this->m_log.write(this->getTime(), text);
    if (status == EmgLogStatus::WRITE_FAILED) {
        this->log_WARNING_LO_LogFileFailed(Emg_LogProblem::WRITE_FAILED);
    } else if (status == EmgLogStatus::FULL) {
        this->log_WARNING_LO_LogFileFailed(Emg_LogProblem::FULL);
    }
}

void Emg::logf(U8 level, const char* format, ...) {
    if (!this->m_log.isOpen()) {
        return;
    }
    char text[Svc::EmgCfg::MAX_LOG_LINE];
    va_list arguments;
    va_start(arguments, format);
    // A line that does not fit is cut here, and EmgLog::write marks one that is still too long
    (void)::vsnprintf(text, sizeof(text), format, arguments);
    va_end(arguments);
    this->logWrite(level, text);
}

void Emg::openLog() {
    this->m_log.close();
    U32 runSeconds = 0;
    {
        Os::ScopeLock lock(this->m_stateLock);
        EmgPersistentState& persistent = this->state();
        if (persistent.logEnabled == 0U) {
            return;
        }
        runSeconds = persistent.logRunSeconds;
    }
    if (this->m_logDirectory[0] == '\0') {
        this->log_WARNING_LO_LogFileFailed(Emg_LogProblem::NOT_CONFIGURED);
        return;
    }
    switch (this->m_log.open(this->m_logDirectory, runSeconds)) {
        case EmgLogStatus::OK:
            break;
        case EmgLogStatus::PATH_TOO_LONG:
            this->log_WARNING_LO_LogFileFailed(Emg_LogProblem::PATH_TOO_LONG);
            break;
        case EmgLogStatus::DIRECTORY_FAILED:
            this->log_WARNING_LO_LogFileFailed(Emg_LogProblem::DIRECTORY_FAILED);
            break;
        default:
            this->log_WARNING_LO_LogFileFailed(Emg_LogProblem::OPEN_FAILED);
            break;
    }
}

void Emg::reportDpCheckFailed(U32 productId, Emg_DpProblem problem, U32 offset) {
    this->log_WARNING_LO_DpCheckFailed(productId, problem, offset);
    char name[48];
    enumName(problem, name, sizeof(name));
    this->logf(1, "data product 0x%x check failed: %s at data offset %u", static_cast<unsigned>(productId), name,
               static_cast<unsigned>(offset));
}

void Emg::recordCheck(Emg_CheckCategory category, bool passed, FwEventIdType checkedId, U32 line) {
    static_assert(static_cast<FwSizeType>(Emg_CheckCategory::NUM_CONSTANTS) == EMG_CHECK_CATEGORY_COUNT,
                  "persistent counters must cover every check category");
    const FwSizeType index = static_cast<FwSizeType>(category.e);
    // The category indexes the counter arrays
    FW_ASSERT(index < EMG_CHECK_CATEGORY_COUNT, static_cast<FwAssertArgType>(index));
    {
        Os::ScopeLock lock(this->m_stateLock);
        EmgPersistentState& persistent = this->state();
        persistent.checksExecuted[index]++;
        if (!passed) {
            persistent.checksFailed[index]++;
        }
        persistent.updateCrc();
    }
    char name[48];
    enumName(category, name, sizeof(name));
    if (!passed) {
        this->log_WARNING_LO_CheckFailed(category, static_cast<U32>(checkedId), line);
        this->logf(1, "check failed: %s id 0x%x at line %u", name, static_cast<unsigned>(checkedId),
                   static_cast<unsigned>(line));
    } else {
        this->logf(2, "check passed: %s id 0x%x at line %u", name, static_cast<unsigned>(checkedId),
                   static_cast<unsigned>(line));
    }
}

bool Emg::waitForEvent(FwEventIdType id, const U8* expected, FwSizeType expectedSize, U32 timeoutMs) {
    EmgWait wait(timeoutMs);
    bool found = this->m_history.find(id, expected, expectedSize);
    // Bounded by count as well as by time, so a pause that returns early cannot spin forever
    for (U32 poll = 0; (poll < wait.maxPolls()) && !found && !wait.expired(); poll++) {
        wait.pause();
        found = this->m_history.find(id, expected, expectedSize);
    }
    return found;
}

void Emg::reportSavedFatals() {
    U32 ids[Svc::EmgCfg::MAX_FATALS_SAVED] = {};
    U32 count = 0;
    {
        Os::ScopeLock lock(this->m_stateLock);
        EmgPersistentState& persistent = this->state();
        count = persistent.numFatals;
        const U32 capacity = static_cast<U32>(Svc::EmgCfg::MAX_FATALS_SAVED);
        FW_ASSERT(count <= capacity, static_cast<FwAssertArgType>(count));
        // A full ring starts at the entry after the newest; a partly full one starts at 0
        const U32 oldest = (count < capacity) ? 0U : ((persistent.fatalTail + 1U) % capacity);
        for (U32 i = 0; i < count; i++) {
            ids[i] = persistent.fatalIds[(oldest + i) % capacity];
        }
        persistent.numFatals = 0U;
        persistent.fatalTail = 0U;
        persistent.updateCrc();
    }
    this->m_keepHistoryOnce = (count > 0U);
    // The original time was not saved, so the events are stamped with the time of this restart
    const Fw::Time now = this->getTime();
    for (U32 i = 0; i < count; i++) {
        this->log_WARNING_HI_SavedFatal(ids[i]);
        // Put them back in the history too, so a test can verify a FATAL that came before a reset with verifyEvent
        FwSizeType cleared = 0;
        const EmgEventAddResult added = this->m_history.addSynthetic(static_cast<FwEventIdType>(ids[i]), now, cleared);
        // Nothing has been recorded yet on a restart, so the history cannot be full
        FW_ASSERT(added == EmgEventAddResult::RECORDED, static_cast<FwAssertArgType>(added));
    }
}

bool Emg::isRunnerQuiescent() const {
    return (this->m_runnerState == Emg_RunnerState::IDLE) || (this->m_runnerState == Emg_RunnerState::FINISHED);
}

// ----------------------------------------------------------------------
// Test runner
// ----------------------------------------------------------------------

Emg_ControlFileError Emg::controlFileReason(EmgControlFileStatus status) {
    switch (status) {
        case EmgControlFileStatus::NOT_FOUND:
            return Emg_ControlFileError::NOT_FOUND;
        case EmgControlFileStatus::BAD_LINE:
            return Emg_ControlFileError::BAD_LINE;
        case EmgControlFileStatus::TOO_LONG:
            return Emg_ControlFileError::TOO_LONG;
        case EmgControlFileStatus::OPEN_FAILED:
        case EmgControlFileStatus::OK:
        case EmgControlFileStatus::NO_MORE_LINES:
        default:
            // OK and NO_MORE_LINES are not problems and are never reported; the file could not be used, so the
            // nearest reason is the one a file that would not open gives
            return Emg_ControlFileError::OPEN_FAILED;
    }
}

Emg_SuiteLoadError Emg::suiteLoadReason(EmgSuiteProblem problem) {
    switch (problem) {
        case EmgSuiteProblem::FILE_NOT_FOUND:
            return Emg_SuiteLoadError::FILE_NOT_FOUND;
        case EmgSuiteProblem::NO_REGISTER_FN:
            return Emg_SuiteLoadError::NO_REGISTER_FN;
        case EmgSuiteProblem::REGISTER_FAILED:
            return Emg_SuiteLoadError::REGISTER_FAILED;
        case EmgSuiteProblem::NOT_SUPPORTED:
            return Emg_SuiteLoadError::NOT_SUPPORTED;
        case EmgSuiteProblem::LOAD_FAILED:
        case EmgSuiteProblem::NONE:
        default:
            return Emg_SuiteLoadError::LOAD_FAILED;
    }
}

void Emg::setRunnerState(Emg_RunnerState runnerState) {
    this->m_runnerState = runnerState.e;
    this->tlmWrite_State(runnerState);
}

bool Emg::stopRequested() const {
    // const_cast: Os::Mutex locking is not const, and this reads one flag; the flag itself is not modified here
    Os::ScopeLock lock(const_cast<Os::Mutex&>(this->m_stopLock));
    return this->m_stopRequested;
}

void Emg::accountForReset() {
    if (this->m_resetAccounted) {
        return;
    }
    this->m_resetAccounted = true;
    bool resumed = false;
    bool expected = false;
    {
        Os::ScopeLock lock(this->m_stateLock);
        EmgPersistentState& persistent = this->state();
        resumed = (persistent.runInProgress != 0U);
        expected = (persistent.resetExpected != 0U);
        persistent.resetExpected = 0U;
        persistent.updateCrc();
    }
    if (!resumed) {
        return;
    }
    this->log_ACTIVITY_HI_ResumedAfterReset(expected);
    this->logf(0, "resumed after %s reset", expected ? "an expected" : "an unexpected");
    if (!expected) {
        this->log_WARNING_HI_UnexpectedReset();
        this->recordCheck(Emg_CheckCategory::RESET, false, 0U, 0U);
    } else {
        this->recordCheck(Emg_CheckCategory::RESET, true, 0U, 0U);
    }
}

bool Emg::beginRun() {
    if (!this->m_runner.isConfigured()) {
        this->log_WARNING_HI_RunnerNotConfigured();
        return false;
    }
    U32 testLines = 0;
    U32 badLine = 0;
    const EmgControlFileStatus status = this->m_controlFile.count(testLines, badLine);
    if (status != EmgControlFileStatus::OK) {
        this->log_WARNING_HI_ControlFileFailed(controlFileReason(status), badLine, false);
        return false;
    }
    if (testLines == 0U) {
        this->log_WARNING_HI_ControlFileFailed(Emg_ControlFileError::NO_TESTS, 0U, false);
        return false;
    }

    // Each run gets its own budget of throttled events; without this they stay silent for the rest of the boot
    this->log_WARNING_LO_CheckFailed_ThrottleClear();
    this->log_WARNING_LO_DpCheckFailed_ThrottleClear();
    this->log_WARNING_LO_CommandResponseUnexpected_ThrottleClear();
    this->log_WARNING_LO_CommandTimedOut_ThrottleClear();
    this->log_WARNING_LO_CommandNotSent_ThrottleClear();
    this->log_WARNING_LO_CommandQueueFull_ThrottleClear();
    this->log_WARNING_LO_EventHistoryCleared_ThrottleClear();
    this->log_WARNING_LO_EventPacketDropped_ThrottleClear();
    this->log_WARNING_LO_LogFileFailed_ThrottleClear();

    {
        Os::ScopeLock lock(this->m_stateLock);
        EmgPersistentState& persistent = this->state();
        // A new run is named by when it begins; a run resuming after a reset keeps the name it had, so it appends to
        // the same file. This holds even when the time is 0, as it is before the clock is set.
        if (persistent.runInProgress == 0U) {
            persistent.logRunSeconds = this->getTime().getSeconds();
            persistent.updateCrc();
        }
    }
    this->openLog();
    this->accountForReset();
    U32 line = 0;
    U32 test = 0;
    {
        Os::ScopeLock lock(this->m_stateLock);
        EmgPersistentState& persistent = this->state();
        // A run that is not resuming starts its counts afresh; one that is resuming keeps what it has
        if (persistent.runInProgress == 0U) {
            persistent.clearRunCounts();
        }
        // A finished run left the position at 0; starting again begins at the top unless SET_START_POINT moved it
        if (persistent.nextSuiteLine == 0U) {
            persistent.nextSuiteLine = 1U;
            persistent.nextTestNum = EmgPersistentState::NO_TEST;
        }
        persistent.runInProgress = 1U;
        persistent.updateCrc();
        line = persistent.nextSuiteLine;
        test = persistent.nextTestNum;
    }
    {
        Os::ScopeLock lock(this->m_stopLock);
        this->m_stopRequested = false;
    }
    this->m_waitTicks = 0;
    this->m_suiteName[0] = '\0';
    this->m_suiteTestsRun = 0;
    this->m_suiteTestsFailed = 0;
    this->log_ACTIVITY_HI_RunStarted(line, test);
    this->logf(0, "run started at control file line %u, test %u", static_cast<unsigned>(line),
               static_cast<unsigned>(test));
    this->setRunnerState(Emg_RunnerState::RUNNING);
    return true;
}

void Emg::maybeAutoStart() {
    if ((this->m_runnerState != Emg_RunnerState::IDLE) || this->m_autoStartTried) {
        return;
    }
    bool enabled = false;
    {
        Os::ScopeLock lock(this->m_stateLock);
        enabled = (this->state().autoStart != 0U);
    }
    if (!enabled || !this->m_runner.isConfigured() || !this->m_controlFile.exists()) {
        return;
    }
    // One attempt per boot. The file may appear late, so it is checked every tick until it does, but once it is
    // there a run that fails is reported once and not retried every second.
    this->m_autoStartTried = true;
    // The result is not needed: beginRun reports a failure with an event, and the runner stays idle
    (void)this->beginRun();
}

void Emg::endRun(bool stopped) {
    this->m_runner.unloadSuite();
    this->m_suiteName[0] = '\0';
    U32 tests = 0;
    U32 errors = 0;
    {
        Os::ScopeLock lock(this->m_stateLock);
        EmgPersistentState& persistent = this->state();
        tests = persistent.testsRun;
        errors = persistent.totalFailed();
        persistent.runInProgress = 0U;
        persistent.resetExpected = 0U;
        persistent.updateCrc();
    }
    this->log_ACTIVITY_HI_RunFinished(tests, errors, stopped);
    this->logf(0, "run %s: %u tests, %u failed checks", stopped ? "stopped" : "finished", static_cast<unsigned>(tests),
               static_cast<unsigned>(errors));
    this->m_log.close();
    this->setRunnerState(Emg_RunnerState::FINISHED);
}

void Emg::failRun(const EmgNext& next) {
    char reason[48];
    if (next.kind == EmgNextKind::CONTROL_ERROR) {
        this->log_WARNING_HI_ControlFileFailed(controlFileReason(next.controlStatus), next.fileLine, true);
        enumName(controlFileReason(next.controlStatus), reason, sizeof(reason));
        this->logf(0, "control file failed: %s at line %u", reason, static_cast<unsigned>(next.fileLine));
    } else if (next.kind == EmgNextKind::LOAD_ERROR) {
        Fw::LogStringArg name(next.suite);
        this->log_WARNING_HI_SuiteLoadFailed(name, suiteLoadReason(next.problem));
        enumName(suiteLoadReason(next.problem), reason, sizeof(reason));
        this->logf(0, "suite %s failed to load: %s", next.suite, reason);
    } else {
        // MISSING_TEST
        this->log_WARNING_HI_TestNotInSuite(next.suiteLine, next.testNumber);
        this->logf(0, "suite line %u has no test %u", static_cast<unsigned>(next.suiteLine),
                   static_cast<unsigned>(next.testNumber));
    }
    this->endRun(false);
}

U32 Emg::testsFailedSoFar() {
    Os::ScopeLock lock(this->m_stateLock);
    return this->state().testsFailed;
}

void Emg::runChosenTest(const EmgNext& chosen) {
    FW_ASSERT(chosen.kind == EmgNextKind::TEST);
    FW_ASSERT(chosen.test != nullptr);
    FW_ASSERT(chosen.test->function != nullptr);

    U32 executedBefore = 0;
    U32 failedBefore = 0;
    {
        Os::ScopeLock lock(this->m_stateLock);
        const EmgPersistentState& persistent = this->state();
        executedBefore = persistent.totalExecuted();
        failedBefore = persistent.totalFailed();
    }
    this->log_ACTIVITY_LO_TestStarted(chosen.suiteLine, chosen.testNumber);
    this->logf(1, "test started: suite line %u, test %u", static_cast<unsigned>(chosen.suiteLine),
               static_cast<unsigned>(chosen.testNumber));
    // Each test sees only what happens during it. The one exception is the first test after a reset, which keeps the
    // FATALs that were put back in the history, so it can verify them.
    if (!this->m_keepHistoryOnce) {
        this->clearEvents();
    }
    this->m_keepHistoryOnce = false;
    this->clearTlmSamples();
    // The test runs here. It may block, and it may reset the system; the position was saved before this call
    chosen.test->function(*this);

    U32 checks = 0;
    U32 errors = 0;
    {
        Os::ScopeLock lock(this->m_stateLock);
        EmgPersistentState& persistent = this->state();
        checks = persistent.totalExecuted() - executedBefore;
        errors = persistent.totalFailed() - failedBefore;
        persistent.testsRun++;
        if (errors == 0U) {
            persistent.testsPassed++;
        } else {
            persistent.testsFailed++;
        }
        persistent.updateCrc();
    }
    if (errors == 0U) {
        this->log_ACTIVITY_LO_TestPassed(chosen.suiteLine, chosen.testNumber, checks);
        this->logf(0, "test passed: suite line %u, test %u, %u checks", static_cast<unsigned>(chosen.suiteLine),
                   static_cast<unsigned>(chosen.testNumber), static_cast<unsigned>(checks));
    } else {
        this->log_WARNING_HI_TestFailed(chosen.suiteLine, chosen.testNumber, checks, errors);
        this->logf(0, "test FAILED: suite line %u, test %u, %u checks, %u failed",
                   static_cast<unsigned>(chosen.suiteLine), static_cast<unsigned>(chosen.testNumber),
                   static_cast<unsigned>(checks), static_cast<unsigned>(errors));
    }
    this->clearEvents();
    this->clearTlmSamples();
}

void Emg::stepRunner() {
    if (this->m_runnerState == Emg_RunnerState::WAITING) {
        if (this->m_waitTicks > 0U) {
            this->m_waitTicks--;
        }
        if (this->m_waitTicks > 0U) {
            return;
        }
        this->setRunnerState(Emg_RunnerState::RUNNING);
    }
    if (this->m_runnerState != Emg_RunnerState::RUNNING) {
        return;
    }
    if (this->stopRequested()) {
        this->endRun(true);
        return;
    }

    EmgPersistentState snapshot{};
    {
        Os::ScopeLock lock(this->m_stateLock);
        snapshot = this->state();
    }
    const EmgNext next = this->m_runner.next(snapshot);
    if (next.kind == EmgNextKind::DONE) {
        this->endRun(false);
        return;
    }
    if (next.kind != EmgNextKind::TEST) {
        this->failRun(next);
        return;
    }

    // The position moves past the test before it runs and is written to memory, so a test that resets the system
    // resumes at the next one instead of repeating itself forever
    EmgControlFileStatus after = EmgControlFileStatus::OK;
    U32 badLine = 0;
    {
        Os::ScopeLock lock(this->m_stateLock);
        EmgPersistentState& persistent = this->state();
        after = this->m_runner.advance(persistent, next, badLine);
        persistent.updateCrc();
    }
    // A new suite is announced once, as it is loaded
    if (::strncmp(this->m_suiteName, next.suite, sizeof(this->m_suiteName)) != 0) {
        ::strncpy(this->m_suiteName, next.suite, sizeof(this->m_suiteName) - 1);
        this->m_suiteName[sizeof(this->m_suiteName) - 1] = '\0';
        this->m_suiteTestsRun = 0;
        this->m_suiteTestsFailed = 0;
        Fw::LogStringArg name(next.suite);
        this->log_ACTIVITY_HI_SuiteStarted(name, next.suiteLine, this->m_runner.loadedNumTests());
        this->logf(0, "suite %s started: line %u, %u tests", next.suite, static_cast<unsigned>(next.suiteLine),
                   static_cast<unsigned>(this->m_runner.loadedNumTests()));
        Fw::TlmString suiteTlm(next.suite);
        this->tlmWrite_CurrentSuite(suiteTlm);
    }
    const bool lastOfSuite = this->m_runner.isLastTestOfSuite();
    this->tlmWrite_CurrentSuiteLine(next.suiteLine);
    this->tlmWrite_CurrentTest(next.testNumber);
    const U32 failedBefore = this->testsFailedSoFar();
    this->runChosenTest(next);
    this->m_suiteTestsRun++;
    if (this->testsFailedSoFar() != failedBefore) {
        this->m_suiteTestsFailed++;
    }
    this->m_runner.finishTest();
    if (lastOfSuite) {
        Fw::LogStringArg name(next.suite);
        this->log_ACTIVITY_HI_SuiteResult(name, this->m_suiteTestsRun, this->m_suiteTestsFailed);
        this->logf(0, "suite %s result: %u run, %u failed", next.suite, static_cast<unsigned>(this->m_suiteTestsRun),
                   static_cast<unsigned>(this->m_suiteTestsFailed));
        this->m_suiteName[0] = '\0';
    }

    {
        Os::ScopeLock lock(this->m_stateLock);
        const EmgPersistentState& persistent = this->state();
        this->tlmWrite_TestsRun(persistent.testsRun);
        this->tlmWrite_TestsPassed(persistent.testsPassed);
        this->tlmWrite_TestsFailed(persistent.testsFailed);
        this->tlmWrite_TotalErrors(persistent.totalFailed());
    }

    if ((after != EmgControlFileStatus::OK) && (after != EmgControlFileStatus::NO_MORE_LINES)) {
        // The line after this one could not be read: report it, and the run ends
        EmgNext problem;
        problem.kind = EmgNextKind::CONTROL_ERROR;
        problem.controlStatus = after;
        problem.fileLine = badLine;
        this->failRun(problem);
        return;
    }
    if (after == EmgControlFileStatus::NO_MORE_LINES) {
        this->endRun(false);
        return;
    }
    if (this->stopRequested()) {
        this->endRun(true);
        return;
    }
    this->m_waitTicks = static_cast<U32>(Svc::EmgCfg::WAIT_BETWEEN_TESTS_SEC);
    this->setRunnerState(Emg_RunnerState::WAITING);
}

// ----------------------------------------------------------------------
// Handler implementations for typed input ports
// ----------------------------------------------------------------------

void Emg::cmdResponseIn_handler(FwIndexType portNum, FwOpcodeType opCode, U32 cmdSeq, const Fw::CmdResponse& response) {
    // The dispatcher returns the context the command was sent with in the sequence field. A response that answers
    // no waiting test, such as one that arrives after the test gave up, is dropped.
    (void)this->m_cmdTracker.offer(cmdSeq, opCode, response);
}

void Emg::eventPktIn_handler(FwIndexType portNum, Fw::ComBuffer& data, U32 context) {
    FwSizeType cleared = 0;
    const EmgEventAddResult result =
        this->m_history.add(data.getBuffAddr(), static_cast<FwSizeType>(data.getSize()), cleared);
    if (result == EmgEventAddResult::RECORDED_CLEARED) {
        this->log_WARNING_LO_EventHistoryCleared(static_cast<U32>(cleared));
    } else if (result == EmgEventAddResult::UNDECODABLE) {
        this->log_WARNING_LO_EventPacketDropped();
    }
    // A packet that is not an event is ignored: the tap carries only event packets, so it is not worth an event
}

void Emg::fatalIn_handler(FwIndexType portNum, FwEventIdType Id) {
    {
        Os::ScopeLock lock(this->m_stateLock);
        EmgPersistentState& persistent = this->state();
        const U32 capacity = static_cast<U32>(Svc::EmgCfg::MAX_FATALS_SAVED);
        // The first entry goes at 0; after that each entry goes after the newest, overwriting the oldest when full
        const U32 next = (persistent.numFatals == 0U) ? 0U : ((persistent.fatalTail + 1U) % capacity);
        FW_ASSERT(next < capacity, static_cast<FwAssertArgType>(next));
        persistent.fatalIds[next] = static_cast<U32>(Id);
        persistent.fatalTail = next;
        if (persistent.numFatals < capacity) {
            persistent.numFatals++;
        }
        persistent.updateCrc();
    }
    // Forwarded after saving, so wiring EMG in never hides a FATAL
    if (this->isConnected_fatalOut_OutputPort(0)) {
        this->fatalOut_out(0, Id);
    }
}

void Emg::pingIn_handler(FwIndexType portNum, U32 key) {
    this->pingOut_out(0, key);
}

void Emg::schedIn_handler(FwIndexType portNum, U32 context) {
    this->tlmWrite_EventsRecorded(static_cast<U32>(this->m_history.count()));
    this->tlmWrite_EventHistoryOverflows(this->m_history.overflows());
    this->maybeAutoStart();
    this->stepRunner();
}

void Emg::tlmTapIn_handler(FwIndexType portNum, FwChanIdType id, Fw::Time& timeTag, Fw::TlmBuffer& val) {
    this->m_tlmHistory.add(id, timeTag, val.getBuffAddr(), static_cast<FwSizeType>(val.getSize()));
    // Forwarded after recording, so wiring EMG in never hides a channel
    if (this->isConnected_tlmTapOut_OutputPort(0)) {
        this->tlmTapOut_out(0, id, timeTag, val);
    }
}

// ----------------------------------------------------------------------
// Handler implementations for commands
// ----------------------------------------------------------------------

void Emg::commandQueueFull(FwOpcodeType opCode, U32 cmdSeq) {
    this->log_WARNING_LO_CommandQueueFull(static_cast<U32>(opCode));
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::EXECUTION_ERROR);
}

void Emg::START_cmdOverflowHook(FwOpcodeType opCode, U32 cmdSeq) {
    this->commandQueueFull(opCode, cmdSeq);
}

void Emg::SET_START_POINT_cmdOverflowHook(FwOpcodeType opCode, U32 cmdSeq) {
    this->commandQueueFull(opCode, cmdSeq);
}

void Emg::SET_VERBOSITY_cmdOverflowHook(FwOpcodeType opCode, U32 cmdSeq) {
    this->commandQueueFull(opCode, cmdSeq);
}

void Emg::SET_AUTO_START_cmdOverflowHook(FwOpcodeType opCode, U32 cmdSeq) {
    this->commandQueueFull(opCode, cmdSeq);
}

void Emg::SET_LOG_ENABLED_cmdOverflowHook(FwOpcodeType opCode, U32 cmdSeq) {
    this->commandQueueFull(opCode, cmdSeq);
}


void Emg::START_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    if (!this->isRunnerQuiescent()) {
        this->log_WARNING_LO_CommandIgnored(static_cast<U32>(opCode), this->m_runnerState.load());
        this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::EXECUTION_ERROR);
        return;
    }
    // beginRun reports why it failed
    if (!this->beginRun()) {
        this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::EXECUTION_ERROR);
        return;
    }
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
}

void Emg::stop() {
    {
        Os::ScopeLock lock(this->m_stopLock);
        this->m_stopRequested = true;
    }
    this->log_ACTIVITY_HI_StopRequested(this->m_runnerState.load());
}

void Emg::STOP_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    this->stop();
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
}

void Emg::SET_START_POINT_cmdHandler(FwOpcodeType opCode, U32 cmdSeq, U32 suiteLine, U32 testNum) {
    if (!this->isRunnerQuiescent()) {
        this->log_WARNING_LO_CommandIgnored(static_cast<U32>(opCode), this->m_runnerState.load());
        this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::EXECUTION_ERROR);
        return;
    }
    Os::ScopeLock lock(this->m_stateLock);
    EmgPersistentState& persistent = this->state();
    persistent.nextSuiteLine = (suiteLine == 0U) ? 1U : suiteLine;
    persistent.nextTestNum = testNum;
    persistent.updateCrc();
    this->log_ACTIVITY_HI_StartPointSet(persistent.nextSuiteLine, persistent.nextTestNum);
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
}

void Emg::SET_VERBOSITY_cmdHandler(FwOpcodeType opCode, U32 cmdSeq, U8 level) {
    if (level > EmgPersistentState::MAX_VERBOSITY) {
        this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::VALIDATION_ERROR);
        return;
    }
    Os::ScopeLock lock(this->m_stateLock);
    EmgPersistentState& persistent = this->state();
    persistent.verbosity = level;
    persistent.updateCrc();
    this->log_ACTIVITY_LO_VerbositySet(level);
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
}

void Emg::SET_AUTO_START_cmdHandler(FwOpcodeType opCode, U32 cmdSeq, const Fw::Enabled& enable) {
    // An out-of-range enum is rejected by the generated deserializer before this handler runs
    Os::ScopeLock lock(this->m_stateLock);
    EmgPersistentState& persistent = this->state();
    persistent.autoStart = (enable == Fw::Enabled::ENABLED) ? 1U : 0U;
    persistent.updateCrc();
    this->log_ACTIVITY_HI_AutoStartSet(enable);
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
}

void Emg::SET_LOG_ENABLED_cmdHandler(FwOpcodeType opCode, U32 cmdSeq, const Fw::Enabled& enable) {
    // An out-of-range enum is rejected by the generated deserializer before this handler runs
    {
        Os::ScopeLock lock(this->m_stateLock);
        EmgPersistentState& persistent = this->state();
        persistent.logEnabled = (enable == Fw::Enabled::ENABLED) ? 1U : 0U;
        persistent.updateCrc();
    }
    this->log_ACTIVITY_HI_LogEnabledSet(enable);
    if (enable == Fw::Enabled::ENABLED) {
        // A run already under way starts its log now; one that is not starts it when it begins
        if ((this->m_runnerState == Emg_RunnerState::RUNNING) || (this->m_runnerState == Emg_RunnerState::WAITING)) {
            this->openLog();
        }
    } else {
        this->m_log.close();
    }
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
}

}  // namespace Svc
