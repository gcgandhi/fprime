// ======================================================================
// \title  Emg.cpp
// \brief  Onboard integration-test harness component
// ======================================================================

#include <Fw/Types/Assert.hpp>
#include <Svc/Emg/Emg.hpp>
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
      m_runner(),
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
    this->resetRequest_out(0);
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
    return this->verifyEvent(id, arguments.getBuffAddr(), static_cast<FwSizeType>(arguments.getSize()), timeoutMs, line);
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
    if (!passed) {
        this->log_WARNING_LO_CheckFailed(category, static_cast<U32>(checkedId), line);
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
    this->m_runnerState = runnerState;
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
        this->log_WARNING_HI_ControlFileFailed(controlFileReason(status), badLine);
        return false;
    }
    if (testLines == 0U) {
        this->log_WARNING_HI_ControlFileFailed(Emg_ControlFileError::NO_TESTS, 0U);
        return false;
    }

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
    this->setRunnerState(Emg_RunnerState::FINISHED);
}

void Emg::failRun(const EmgNext& next) {
    if (next.kind == EmgNextKind::CONTROL_ERROR) {
        this->log_WARNING_HI_ControlFileFailed(controlFileReason(next.controlStatus), next.fileLine);
    } else if (next.kind == EmgNextKind::LOAD_ERROR) {
        Fw::LogStringArg name(next.suite);
        this->log_WARNING_HI_SuiteLoadFailed(name, suiteLoadReason(next.problem));
    } else {
        // MISSING_TEST
        this->log_WARNING_HI_TestNotInSuite(next.suiteLine, next.testNumber);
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
    } else {
        this->log_WARNING_HI_TestFailed(chosen.suiteLine, chosen.testNumber, checks, errors);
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
    const EmgEventAddResult result = this->m_history.add(data.getBuffAddr(), static_cast<FwSizeType>(data.getSize()), cleared);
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

void Emg::START_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    if (!this->isRunnerQuiescent()) {
        this->log_WARNING_LO_CommandIgnored(this->m_runnerState);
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
    this->log_ACTIVITY_HI_StopRequested(this->m_runnerState);
}

void Emg::STOP_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    this->stop();
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
}

void Emg::SET_START_POINT_cmdHandler(FwOpcodeType opCode, U32 cmdSeq, U32 suiteLine, U32 testNum) {
    if (!this->isRunnerQuiescent()) {
        this->log_WARNING_LO_CommandIgnored(this->m_runnerState);
        this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::EXECUTION_ERROR);
        return;
    }
    Os::ScopeLock lock(this->m_stateLock);
    EmgPersistentState& persistent = this->state();
    persistent.nextSuiteLine = (suiteLine == 0U) ? 1U : suiteLine;
    persistent.nextTestNum = (testNum == 0U) ? 1U : testNum;
    // The next run starts here, not from where the last one ended
    persistent.lastSuiteLine = 0U;
    persistent.lastTestNum = EmgPersistentState::NO_TEST;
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

}  // namespace Svc
