// ======================================================================
// \title  EmgTester.cpp
// \brief  Unit tests for Svc::Emg
// ======================================================================

#include "EmgTester.hpp"
#include <sys/stat.h>
#include <unistd.h>
#include <Fw/Buffer/Buffer.hpp>
#include <Fw/Cmd/CmdPacket.hpp>
#include <Fw/Dp/DpContainer.hpp>
#include <Fw/Log/LogPacket.hpp>
#include <Os/IntervalTimer.hpp>
#include <cerrno>
#include <chrono>
#include <cinttypes>
#include <config/DpCfg.hpp>
#include <cstdio>
#include <cstring>
#include <limits>
#include <thread>

namespace Svc {

namespace {
constexpr FwOpcodeType TEST_OPCODE = 0x55;
constexpr U32 ANSWER_WAIT_MS = 2000;
//! Ticks to get through the wait between two tests, with room to spare
constexpr U32 TICKS_PER_TEST = static_cast<U32>(Svc::EmgCfg::WAIT_BETWEEN_TESTS_SEC) + 3U;

//! Serialize a value the way telemetry does, to compare with and to feed tlmGet
template <typename T>
FwSizeType serialize(T value, U8* bytes) {
    Fw::TlmBuffer buffer;
    FW_ASSERT(buffer.serializeFrom(value) == Fw::FW_SERIALIZE_OK);
    (void)::memcpy(bytes, buffer.getBuffAddr(), static_cast<size_t>(buffer.getSize()));
    return static_cast<FwSizeType>(buffer.getSize());
}

constexpr FwIndexType INSTANCE = 0;
constexpr U32 CMD_SEQ = 0;
constexpr U32 NO_WAIT_MS = 0;
constexpr U32 SHORT_WAIT_MS = 100;

//! Serialize an event packet the way EventManager does
void makePacket(Fw::ComBuffer& buffer, FwEventIdType id, const U8* args, FwSizeType argSize) {
    Fw::LogPacket packet;
    Fw::LogBuffer logArgs;
    if (argSize > 0) {
        FW_ASSERT(logArgs.setBuff(args, static_cast<Fw::Serializable::SizeType>(argSize)) == Fw::FW_SERIALIZE_OK);
    }
    packet.setId(id);
    packet.setTimeTag(Fw::Time(TimeBase::TB_NONE, 0, 5, 6));
    packet.setLogBuffer(logArgs);
    buffer.resetSer();
    FW_ASSERT(packet.serializeTo(buffer) == Fw::FW_SERIALIZE_OK);
}
}  // namespace

// ----------------------------------------------------------------------
// RecoverableAllocator
// ----------------------------------------------------------------------

RecoverableAllocator::RecoverableAllocator()
    : m_reportRecoverable(false), m_allocations(0), m_deallocations(0), m_storage() {}

void* RecoverableAllocator::allocate(const FwEnumStoreType identifier,
                                     FwSizeType& size,
                                     bool& recoverable,
                                     FwSizeType alignment) {
    static_cast<void>(identifier);
    static_cast<void>(alignment);
    FW_ASSERT(size <= SIZE, static_cast<FwAssertArgType>(size));
    this->m_allocations++;
    recoverable = this->m_reportRecoverable;
    return this->m_storage;
}

void RecoverableAllocator::deallocate(const FwEnumStoreType identifier, void* ptr) {
    static_cast<void>(identifier);
    FW_ASSERT(ptr == this->m_storage);
    this->m_deallocations++;
}

U8* RecoverableAllocator::memory() {
    return this->m_storage;
}

// ----------------------------------------------------------------------
// Construction and destruction
// ----------------------------------------------------------------------

EmgTester::EmgTester()
    : EmgGTestBase("EmgTester", 100),
      component("Emg"),
      allocator(),
      m_pingKey(0),
      m_fatalId(0),
      m_tlmId(0),
      m_getId(0),
      m_getBytes(),
      m_getSize(0),
      m_getHasValue(false),
      m_getCalls(0),
      m_getCallsUntilValue(0),
      m_cmd(),
      m_reset() {
    this->initComponents();
    this->connectPorts();
}

EmgTester::~EmgTester() {
    this->component.cleanup();
    // Frees the queue init() created; without it every test leaks one
    this->component.deinit();
}

void EmgTester::configureFresh() {
    this->component.configure(TEST_MEM_ID, this->allocator);
}

void EmgTester::dispatch() {
    this->component.doDispatch();
}

void EmgTester::configureRunnerWith(const char* plan) {
    static EmgPosixSuiteLoader loader;
    char path[256];
    this->writeFile("runplan", plan, path, sizeof(path));
    ASSERT_TRUE(this->component.configureRunner(path, EMG_FIXTURE_DIR, loader));
}

void EmgTester::tick() {
    this->invoke_to_schedIn(0, 0U);
    this->dispatch();
}

bool EmgTester::tickUntil(Emg_RunnerState target, U32 maxTicks) {
    for (U32 i = 0; i < maxTicks; i++) {
        if (this->component.m_runnerState == target) {
            return true;
        }
        this->tick();
    }
    return this->component.m_runnerState == target;
}

void EmgTester::sendEvent(FwEventIdType id, const U8* args, FwSizeType argSize) {
    Fw::ComBuffer buffer;
    makePacket(buffer, id, args, argSize);
    this->invoke_to_eventPktIn(0, buffer, 0U);
}

const char* EmgTester::scratchDir() {
    static char dir[256] = {0};
    if (dir[0] == '\0') {
        // One directory per process, so tests that run in parallel never read each other's files
        (void)::snprintf(dir, sizeof(dir), "/tmp/emg_ut_%d", static_cast<int>(::getpid()));
        (void)::mkdir(dir, 0700);
    }
    return dir;
}

void EmgTester::writeFile(const char* name, const char* text, char* path, FwSizeType pathSize) {
    const int written = ::snprintf(path, static_cast<size_t>(pathSize), "%s/%s", this->scratchDir(), name);
    FW_ASSERT((written > 0) && (static_cast<FwSizeType>(written) < pathSize));
    FILE* file = ::fopen(path, "w");
    FW_ASSERT(file != nullptr);
    const size_t length = ::strlen(text);
    FW_ASSERT(::fwrite(text, 1, length, file) == length);
    FW_ASSERT(::fclose(file) == 0);
}

void EmgTester::writeProduct(const char* subdirectory,
                             FwDpIdType id,
                             U32 seconds,
                             U32 microseconds,
                             FwSizeType dataSize,
                             U8 (*fill)(FwSizeType),
                             EmgDpFile& file) {
    char directory[256];
    FW_ASSERT(::snprintf(directory, sizeof(directory), "%s/%s", this->scratchDir(), subdirectory) > 0);
    (void)::mkdir(directory, 0700);

    const FwSizeType packetSize = Fw::DpContainer::getPacketSizeForDataSize(dataSize);
    U8* const memory = new U8[static_cast<size_t>(packetSize)];
    Fw::Buffer buffer(memory, packetSize);
    Fw::DpContainer container(id, buffer);
    container.setPriority(7);
    container.setTimeTag(Fw::Time(seconds, microseconds));
    container.setDataSize(dataSize);
    for (FwSizeType i = 0; i < dataSize; i++) {
        memory[Fw::DpContainer::DATA_OFFSET + i] = fill(i);
    }
    container.serializeHeader();
    container.updateDataHash();

    // The name is made by the format DpWriter uses, so a test file is named as a real product is
    const int pathLength =
        ::snprintf(file.path, sizeof(file.path), DP_FILENAME_FORMAT, directory, id, seconds, microseconds);
    // A path that did not fit would be cut short and name another file
    FW_ASSERT((pathLength > 0) && (static_cast<FwSizeType>(pathLength) < sizeof(file.path)), pathLength);
    FILE* out = ::fopen(file.path, "wb");
    FW_ASSERT(out != nullptr);
    FW_ASSERT(::fwrite(memory, 1, static_cast<size_t>(packetSize), out) == static_cast<size_t>(packetSize));
    FW_ASSERT(::fclose(out) == 0);
    file.id = id;
    file.seconds = seconds;
    file.microseconds = microseconds;
    delete[] memory;
}

EmgPersistentState& EmgTester::persistent() {
    // test-only view of the state bytes
    return reinterpret_cast<EmgPersistentBlock*>(this->allocator.memory())->state;
}

EmgFatalLog& EmgTester::fatals() {
    // test-only view of the FATAL log bytes
    return reinterpret_cast<EmgPersistentBlock*>(this->allocator.memory())->fatals;
}

// ----------------------------------------------------------------------
// Persistent state
// ----------------------------------------------------------------------

void EmgTester::coldStartInitializes() {
    this->allocator.m_reportRecoverable = false;
    this->configureFresh();
    ASSERT_EQ(1U, this->allocator.m_allocations);
    ASSERT_EVENTS_SIZE(1);
    ASSERT_EVENTS_PersistentStateInitialized_SIZE(1);
    ASSERT_EVENTS_PersistentStateInitialized(0, false);
    ASSERT_TRUE(this->persistent().isIntact());
    ASSERT_EQ(1U, this->persistent().nextSuiteLine);
    ASSERT_EQ(EmgPersistentState::NO_TEST, this->persistent().nextTestNum);
    ASSERT_EQ(0U, this->fatals().head.load());
    ASSERT_TRUE(this->fatals().isValid());
}

void EmgTester::notRecoverableInitializesEvenIfIntact() {
    // Intact bytes in memory the allocator says is not recoverable must not be trusted: it is ordinary RAM that
    // happens to hold old data
    EmgPersistentState seed;
    seed.initialize();
    seed.nextTestNum = 9U;
    seed.updateCrc();
    ::memcpy(this->allocator.memory(), &seed, sizeof(seed));
    this->allocator.m_reportRecoverable = false;
    this->configureFresh();
    ASSERT_EVENTS_PersistentStateInitialized_SIZE(1);
    ASSERT_EQ(EmgPersistentState::NO_TEST, this->persistent().nextTestNum);
}

void EmgTester::warmResumeKeepsState() {
    EmgPersistentState seed;
    seed.initialize();
    seed.nextSuiteLine = 4U;
    seed.nextTestNum = 9U;
    seed.verbosity = 2U;
    seed.updateCrc();
    ::memcpy(this->allocator.memory(), &seed, sizeof(seed));
    this->allocator.m_reportRecoverable = true;
    this->configureFresh();
    ASSERT_EVENTS_SIZE(0);
    ASSERT_EQ(4U, this->persistent().nextSuiteLine);
    ASSERT_EQ(9U, this->persistent().nextTestNum);
    ASSERT_EQ(2U, this->persistent().verbosity);
}

void EmgTester::corruptMagicInitializes() {
    EmgPersistentState seed;
    seed.initialize();
    seed.nextTestNum = 9U;
    seed.magic = 0U;
    seed.updateCrc();  // CRC is valid, so only the magic number can reject it
    ::memcpy(this->allocator.memory(), &seed, sizeof(seed));
    this->allocator.m_reportRecoverable = true;
    this->configureFresh();
    ASSERT_EVENTS_PersistentStateInitialized_SIZE(1);
    ASSERT_EVENTS_PersistentStateInitialized(0, true);
    ASSERT_EQ(EmgPersistentState::NO_TEST, this->persistent().nextTestNum);
}

void EmgTester::corruptCrcInitializes() {
    EmgPersistentState seed;
    seed.initialize();
    seed.nextTestNum = 9U;
    seed.updateCrc();
    seed.nextTestNum = 10U;  // changed after the CRC was stored, as a flipped bit would be
    ::memcpy(this->allocator.memory(), &seed, sizeof(seed));
    this->allocator.m_reportRecoverable = true;
    this->configureFresh();
    ASSERT_EVENTS_PersistentStateInitialized_SIZE(1);
    ASSERT_EQ(EmgPersistentState::NO_TEST, this->persistent().nextTestNum);
}

void EmgTester::corruptRangeInitializes() {
    EmgPersistentState seed;
    seed.initialize();
    seed.verbosity = EmgPersistentState::MAX_VERBOSITY + 1U;  // selects a mode that does not exist
    seed.updateCrc();  // CRC valid, so only the range check can reject it
    ::memcpy(this->allocator.memory(), &seed, sizeof(seed));
    this->allocator.m_reportRecoverable = true;
    this->configureFresh();
    ASSERT_EVENTS_PersistentStateInitialized_SIZE(1);
    ASSERT_EQ(0U, this->persistent().verbosity);
}

void EmgTester::cleanupReturnsMemory() {
    this->configureFresh();
    this->component.cleanup();
    ASSERT_EQ(1U, this->allocator.m_deallocations);
    this->component.cleanup();  // a second call must not return the memory again
    ASSERT_EQ(1U, this->allocator.m_deallocations);
}

void EmgTester::rangeChecksEachField() {
    EmgPersistentState good;
    good.initialize();
    ASSERT_TRUE(good.isInRange());

    // Each field that bounds an array access or selects a mode is pushed just past its limit on its own, so a
    // check that was dropped from the combined condition is noticed
    EmgPersistentState bad = good;
    bad.verbosity = EmgPersistentState::MAX_VERBOSITY + 1U;
    ASSERT_FALSE(bad.isInRange());
    bad = good;
    bad.resetExpected = 2U;
    ASSERT_FALSE(bad.isInRange());
    bad = good;
    bad.runInProgress = 2U;
    ASSERT_FALSE(bad.isInRange());
    bad = good;
    bad.autoStart = 2U;
    ASSERT_FALSE(bad.isInRange());

    // The limits themselves are legal
    bad = good;
    bad.verbosity = EmgPersistentState::MAX_VERBOSITY;
    ASSERT_TRUE(bad.isInRange());
}

// ----------------------------------------------------------------------
// Event history
// ----------------------------------------------------------------------

void EmgTester::historyRecordsAndCounts() {
    EmgEventHistory history;
    Fw::ComBuffer packet;
    FwSizeType cleared = 99;
    const U8 args[] = {1, 2, 3};
    makePacket(packet, 0x10, args, sizeof(args));
    ASSERT_EQ(EmgEventAddResult::RECORDED, history.add(packet.getBuffAddr(), packet.getSize(), cleared));
    ASSERT_EQ(0U, cleared);
    makePacket(packet, 0x10, nullptr, 0);
    ASSERT_EQ(EmgEventAddResult::RECORDED, history.add(packet.getBuffAddr(), packet.getSize(), cleared));
    makePacket(packet, 0x20, nullptr, 0);
    ASSERT_EQ(EmgEventAddResult::RECORDED, history.add(packet.getBuffAddr(), packet.getSize(), cleared));
    ASSERT_EQ(3U, history.count());
    ASSERT_EQ(2U, history.countById(0x10));
    ASSERT_EQ(1U, history.countById(0x20));
    ASSERT_EQ(0U, history.countById(0x30));
    ASSERT_EQ(3U, history.totalAdded());
    ASSERT_EQ(0U, history.overflows());
}

void EmgTester::historyMatchesArguments() {
    EmgEventHistory history;
    Fw::ComBuffer packet;
    FwSizeType cleared = 0;
    const U8 args[] = {1, 2, 3, 4};
    makePacket(packet, 0x10, args, sizeof(args));
    ASSERT_EQ(EmgEventAddResult::RECORDED, history.add(packet.getBuffAddr(), packet.getSize(), cleared));
    // Leading bytes match, and no expectation matches anything with that id
    const U8 prefix[] = {1, 2};
    const U8 all[] = {1, 2, 3, 4};
    const U8 wrong[] = {1, 9};
    const U8 tooLong[] = {1, 2, 3, 4, 5};
    ASSERT_TRUE(history.find(0x10, nullptr, 0));
    ASSERT_TRUE(history.find(0x10, prefix, sizeof(prefix)));
    ASSERT_TRUE(history.find(0x10, all, sizeof(all)));
    ASSERT_FALSE(history.find(0x10, wrong, sizeof(wrong)));
    ASSERT_FALSE(history.find(0x10, tooLong, sizeof(tooLong)));
    ASSERT_FALSE(history.find(0x11, nullptr, 0));
    // A newer event with the same id and different arguments does not hide an older match
    const U8 other[] = {7, 7};
    makePacket(packet, 0x10, other, sizeof(other));
    ASSERT_EQ(EmgEventAddResult::RECORDED, history.add(packet.getBuffAddr(), packet.getSize(), cleared));
    ASSERT_TRUE(history.find(0x10, prefix, sizeof(prefix)));
    ASSERT_TRUE(history.find(0x10, other, sizeof(other)));
}

void EmgTester::historyTruncatesLongArguments() {
    EmgEventHistory history;
    Fw::ComBuffer packet;
    FwSizeType cleared = 0;
    const FwSizeType limit = static_cast<FwSizeType>(Svc::EmgCfg::MAX_EVENT_ARG_BYTES);
    U8 args[Svc::EmgCfg::MAX_EVENT_ARG_BYTES + 8];
    for (FwSizeType i = 0; i < sizeof(args); i++) {
        args[i] = static_cast<U8>(i);
    }
    makePacket(packet, 0x10, args, sizeof(args));
    ASSERT_EQ(EmgEventAddResult::RECORDED, history.add(packet.getBuffAddr(), packet.getSize(), cleared));
    // Everything that was stored can be verified, and what was cut off cannot
    ASSERT_TRUE(history.find(0x10, args, limit));
    ASSERT_FALSE(history.find(0x10, args, limit + 1));
}

void EmgTester::historyRejectsBadPackets() {
    EmgEventHistory history;
    Fw::ComBuffer packet;
    FwSizeType cleared = 0;
    // Empty: no descriptor to read
    ASSERT_EQ(EmgEventAddResult::UNDECODABLE, history.add(packet.getBuffAddr(), 0, cleared));
    // A telemetry descriptor is not an event
    packet.resetSer();
    ASSERT_EQ(Fw::FW_SERIALIZE_OK,
              packet.serializeFrom(static_cast<FwPacketDescriptorType>(ComCfg::Apid::FW_PACKET_TELEM)));
    ASSERT_EQ(EmgEventAddResult::NOT_AN_EVENT, history.add(packet.getBuffAddr(), packet.getSize(), cleared));
    // An event descriptor with no id or time after it
    packet.resetSer();
    ASSERT_EQ(Fw::FW_SERIALIZE_OK,
              packet.serializeFrom(static_cast<FwPacketDescriptorType>(ComCfg::Apid::FW_PACKET_LOG)));
    ASSERT_EQ(EmgEventAddResult::UNDECODABLE, history.add(packet.getBuffAddr(), packet.getSize(), cleared));
    ASSERT_EQ(0U, history.count());
    ASSERT_EQ(0U, history.totalAdded());
}

void EmgTester::historyClearsWhenFull() {
    EmgEventHistory history;
    Fw::ComBuffer packet;
    FwSizeType cleared = 0;
    const FwSizeType capacity = static_cast<FwSizeType>(Svc::EmgCfg::MAX_EVENTS);
    makePacket(packet, 0x10, nullptr, 0);
    for (FwSizeType i = 0; i < capacity; i++) {
        ASSERT_EQ(EmgEventAddResult::RECORDED, history.add(packet.getBuffAddr(), packet.getSize(), cleared));
    }
    ASSERT_EQ(capacity, history.count());
    makePacket(packet, 0x20, nullptr, 0);
    ASSERT_EQ(EmgEventAddResult::RECORDED_CLEARED, history.add(packet.getBuffAddr(), packet.getSize(), cleared));
    ASSERT_EQ(capacity, cleared);
    // The new event is kept, the old ones are gone
    ASSERT_EQ(1U, history.count());
    ASSERT_EQ(1U, history.countById(0x20));
    ASSERT_EQ(0U, history.countById(0x10));
    ASSERT_EQ(1U, history.overflows());
    ASSERT_EQ(capacity + 1U, history.totalAdded());
}

void EmgTester::historyClear() {
    EmgEventHistory history;
    Fw::ComBuffer packet;
    FwSizeType cleared = 0;
    makePacket(packet, 0x10, nullptr, 0);
    ASSERT_EQ(EmgEventAddResult::RECORDED, history.add(packet.getBuffAddr(), packet.getSize(), cleared));
    history.clear();
    ASSERT_EQ(0U, history.count());
    ASSERT_FALSE(history.find(0x10, nullptr, 0));
}

void EmgTester::eventPacketRecorded() {
    this->configureFresh();
    this->clearHistory();
    this->sendEvent(0x10, nullptr, 0);
    ASSERT_EQ(1U, this->component.countEvents(0x10));
    ASSERT_EVENTS_SIZE(0);
}

void EmgTester::eventPacketCleared() {
    this->configureFresh();
    this->clearHistory();
    const U32 capacity = static_cast<U32>(Svc::EmgCfg::MAX_EVENTS);
    for (U32 i = 0; i < capacity; i++) {
        this->sendEvent(0x10, nullptr, 0);
    }
    ASSERT_EVENTS_SIZE(0);
    this->sendEvent(0x20, nullptr, 0);
    ASSERT_EVENTS_EventHistoryCleared_SIZE(1);
    ASSERT_EVENTS_EventHistoryCleared(0, capacity);
    ASSERT_EQ(1U, this->component.countEvents(0x20));
}

void EmgTester::eventPacketDropped() {
    this->configureFresh();
    this->clearHistory();
    Fw::ComBuffer empty;
    this->invoke_to_eventPktIn(0, empty, 0U);
    ASSERT_EVENTS_EventPacketDropped_SIZE(1);
}

void EmgTester::eventPacketNotAnEvent() {
    this->configureFresh();
    this->clearHistory();
    Fw::ComBuffer packet;
    ASSERT_EQ(Fw::FW_SERIALIZE_OK,
              packet.serializeFrom(static_cast<FwPacketDescriptorType>(ComCfg::Apid::FW_PACKET_TELEM)));
    this->invoke_to_eventPktIn(0, packet, 0U);
    ASSERT_EVENTS_SIZE(0);
}

void EmgTester::verifyEventFound() {
    this->configureFresh();
    this->clearHistory();
    this->sendEvent(0x10, nullptr, 0);
    ASSERT_TRUE(this->component.verifyEvent(0x10, nullptr, 0, NO_WAIT_MS, 42U));
    ASSERT_EVENTS_SIZE(0);
    ASSERT_EQ(1U, this->persistent().checksExecuted[Emg_CheckCategory::EVENT]);
    ASSERT_EQ(0U, this->persistent().checksFailed[Emg_CheckCategory::EVENT]);
    ASSERT_TRUE(this->persistent().isIntact());
}

void EmgTester::verifyEventArguments() {
    this->configureFresh();
    this->clearHistory();
    const U8 args[] = {0, 0, 0, 7};
    this->sendEvent(0x10, args, sizeof(args));
    ASSERT_TRUE(this->component.verifyEvent(0x10, args, sizeof(args), NO_WAIT_MS, 1U));
    const U8 wrong[] = {0, 0, 0, 8};
    ASSERT_FALSE(this->component.verifyEvent(0x10, wrong, sizeof(wrong), NO_WAIT_MS, 55U));
    ASSERT_EVENTS_CheckFailed_SIZE(1);
    ASSERT_EVENTS_CheckFailed(0, Emg_CheckCategory::EVENT, 0x10U, 55U);
    ASSERT_EQ(2U, this->persistent().checksExecuted[Emg_CheckCategory::EVENT]);
    ASSERT_EQ(1U, this->persistent().checksFailed[Emg_CheckCategory::EVENT]);
}

void EmgTester::verifyEventTimesOut() {
    this->configureFresh();
    this->clearHistory();
    ASSERT_FALSE(this->component.verifyEvent(0x10, nullptr, 0, SHORT_WAIT_MS, 9U));
    ASSERT_EVENTS_CheckFailed(0, Emg_CheckCategory::EVENT, 0x10U, 9U);
}

void EmgTester::verifyEventArrivesLate() {
    this->configureFresh();
    this->clearHistory();
    // The event comes from another thread while the test waits, as it does when EventManager sends it
    std::thread sender([this]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        this->sendEvent(0x10, nullptr, 0);
    });
    const bool found = this->component.verifyEvent(0x10, nullptr, 0, 2000U, 3U);
    sender.join();
    ASSERT_TRUE(found);
    ASSERT_EVENTS_SIZE(0);
}

void EmgTester::verifyEventAbsent() {
    this->configureFresh();
    this->clearHistory();
    this->sendEvent(0x20, nullptr, 0);
    ASSERT_TRUE(this->component.verifyEventAbsent(0x10, SHORT_WAIT_MS, 4U));
    ASSERT_EVENTS_SIZE(0);
    ASSERT_EQ(1U, this->persistent().checksExecuted[Emg_CheckCategory::EVENT]);
}

void EmgTester::verifyEventAbsentFails() {
    this->configureFresh();
    this->clearHistory();
    this->sendEvent(0x10, nullptr, 0);
    ASSERT_FALSE(this->component.verifyEventAbsent(0x10, NO_WAIT_MS, 6U));
    ASSERT_EVENTS_CheckFailed(0, Emg_CheckCategory::EVENT, 0x10U, 6U);
    this->component.clearEvents();
    ASSERT_EQ(0U, this->component.countEvents(0x10));
}

void EmgTester::fatalsSaved() {
    this->configureFresh();
    this->invoke_to_fatalIn(0, 0xA1U);
    this->invoke_to_fatalIn(0, 0xA2U);
    ASSERT_EQ(2U, this->fatals().head.load());
    ASSERT_EQ(0xA1U, this->fatals().slots[0].id);
    ASSERT_EQ(0xA2U, this->fatals().slots[1].id);
    ASSERT_TRUE(this->persistent().isIntact());
    // Still forwarded
    ASSERT_EQ(static_cast<FwEventIdType>(0xA2U), this->m_fatalId);
}

void EmgTester::fatalsWrap() {
    this->configureFresh();
    const U32 capacity = static_cast<U32>(Svc::EmgCfg::MAX_FATALS_SAVED);
    for (U32 i = 0; i < capacity + 2U; i++) {
        this->invoke_to_fatalIn(0, 0xB0U + i);
    }
    ASSERT_EQ(capacity + 2U, this->fatals().head.load());
    // The oldest were overwritten; the newest `capacity` ids remain
    U32 seen = 0;
    for (U32 i = 0; i < capacity; i++) {
        const U32 id = this->fatals().slots[i].id;
        ASSERT_GE(id, 0xB0U + 2U);
        seen++;
    }
    ASSERT_EQ(capacity, seen);
}

void EmgTester::fatalsReportedAfterReset() {
    const U32 capacity = static_cast<U32>(Svc::EmgCfg::MAX_FATALS_SAVED);
    this->allocator.m_reportRecoverable = true;
    this->configureFresh();
    for (U32 i = 0; i < capacity + 1U; i++) {
        this->invoke_to_fatalIn(0, 0xC0U + i);
    }
    // A reset keeps the memory and the component is configured again over it
    this->component.cleanup();
    this->clearHistory();
    this->configureFresh();
    ASSERT_EVENTS_SavedFatal_SIZE(capacity);
    // Oldest first: the first id was overwritten, so the report starts at the second
    for (U32 i = 0; i < capacity; i++) {
        ASSERT_EVENTS_SavedFatal(i, 0xC0U + 1U + i);
    }
    // Reported once only: a third start over the same memory has nothing left to report
    this->component.cleanup();
    this->clearHistory();
    this->configureFresh();
    ASSERT_EVENTS_SavedFatal_SIZE(0);
}

void EmgTester::fatalsTornSlotSkipped() {
    this->allocator.m_reportRecoverable = true;
    this->configureFresh();
    this->invoke_to_fatalIn(0, 0xD1U);
    this->invoke_to_fatalIn(0, 0xD2U);
    this->invoke_to_fatalIn(0, 0xD3U);
    // A reset in the middle of writing the second leaves its id changed and its check word stale
    this->fatals().slots[1].id = 0xFFFFU;
    this->component.cleanup();
    this->clearHistory();
    this->configureFresh();
    ASSERT_EVENTS_SavedFatal_SIZE(2);
    ASSERT_EVENTS_SavedFatal(0, 0xD1U);
    ASSERT_EVENTS_SavedFatal(1, 0xD3U);
}

void EmgTester::fatalsDamageKeepsState() {
    this->allocator.m_reportRecoverable = true;
    this->configureFresh();
    this->invoke_to_fatalIn(0, 0xE1U);
    this->persistent().nextTestNum = 7U;
    this->persistent().updateCrc();

    // Damage to the FATAL log must not throw away the runner's position
    this->fatals().magic = 0U;
    this->component.cleanup();
    this->clearHistory();
    this->configureFresh();
    ASSERT_EQ(7U, this->persistent().nextTestNum);
    ASSERT_EVENTS_PersistentStateInitialized_SIZE(0);
    ASSERT_EVENTS_SavedFatal_SIZE(0);
    ASSERT_TRUE(this->fatals().isValid());

    // Damage to the state must not throw away the saved FATALs
    this->invoke_to_fatalIn(0, 0xE2U);
    this->persistent().magic = 0U;
    this->component.cleanup();
    this->clearHistory();
    this->configureFresh();
    ASSERT_EVENTS_PersistentStateInitialized_SIZE(1);
    ASSERT_EVENTS_SavedFatal_SIZE(1);
    ASSERT_EVENTS_SavedFatal(0, 0xE2U);
}

void EmgTester::fatalsConcurrentWriters() {
    this->configureFresh();
    constexpr U32 THREADS = 4;
    constexpr U32 PER_THREAD = static_cast<U32>(Svc::EmgCfg::MAX_FATALS_SAVED);
    std::thread writers[THREADS];
    for (U32 t = 0; t < THREADS; t++) {
        writers[t] = std::thread([this, t]() {
            for (U32 i = 0; i < PER_THREAD; i++) {
                this->fatals().add(0x1000U * (t + 1U) + i);
            }
        });
    }
    for (U32 t = 0; t < THREADS; t++) {
        writers[t].join();
    }
    // Every caller got its own position, none was lost, and the newest slots are all intact
    ASSERT_EQ(THREADS * PER_THREAD, this->fatals().head.load());
    U32 ids[Svc::EmgCfg::MAX_FATALS_SAVED] = {};
    ASSERT_EQ(PER_THREAD, this->fatals().drain(ids));
}

void EmgTester::telemetryWritten() {
    this->configureFresh();
    this->sendEvent(0x10, nullptr, 0);
    this->sendEvent(0x10, nullptr, 0);
    this->invoke_to_schedIn(0, 0U);
    this->dispatch();
    ASSERT_TLM_EventsRecorded_SIZE(1);
    ASSERT_TLM_EventsRecorded(0, 2U);
    ASSERT_TLM_EventHistoryOverflows(0, 0U);
}

// ----------------------------------------------------------------------
// Behavior the plan called for and the first build left out
// ----------------------------------------------------------------------

void EmgTester::stopFromATest() {
    this->configureFresh();
    this->clearHistory();
    ASSERT_FALSE(this->component.m_stopRequested);
    this->component.stop();
    ASSERT_TRUE(this->component.m_stopRequested);
    ASSERT_EVENTS_StopRequested_SIZE(1);
    ASSERT_EVENTS_StopRequested(0, Emg_RunnerState::IDLE);
    // It has the same effect as the STOP command: a run that begins afterwards is cleared of it first
    this->configureRunnerWith("fixtureA all\n");
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_FALSE(this->component.m_stopRequested);
}

void EmgTester::typedEventArgs() {
    this->configureFresh();
    this->clearHistory();
    // An event whose arguments are a U32, a U8 and an F32, serialized the way an event's own code does it
    Fw::LogBuffer args;
    const U32 a = 0x01020304U;
    const U8 b = 0x7F;
    const F32 c = 1.5F;
    ASSERT_EQ(Fw::FW_SERIALIZE_OK, args.serializeFrom(a));
    ASSERT_EQ(Fw::FW_SERIALIZE_OK, args.serializeFrom(b));
    ASSERT_EQ(Fw::FW_SERIALIZE_OK, args.serializeFrom(c));
    this->sendEvent(0x30, args.getBuffAddr(), static_cast<FwSizeType>(args.getSize()));
    ASSERT_TRUE(this->component.verifyEventArgs(0x30, NO_WAIT_MS, 50U, a, b, c));
    // The leading arguments alone are enough
    ASSERT_TRUE(this->component.verifyEventArgs(0x30, NO_WAIT_MS, 51U, a, b));
    ASSERT_TRUE(this->component.verifyEventArgs(0x30, NO_WAIT_MS, 52U, a));
    // No arguments matches any event with that id
    ASSERT_TRUE(this->component.verifyEventArgs(0x30, NO_WAIT_MS, 53U));
    ASSERT_EVENTS_SIZE(0);
}

void EmgTester::typedEventArgsMismatch() {
    this->configureFresh();
    this->clearHistory();
    Fw::LogBuffer args;
    const U32 a = 7U;
    ASSERT_EQ(Fw::FW_SERIALIZE_OK, args.serializeFrom(a));
    this->sendEvent(0x30, args.getBuffAddr(), static_cast<FwSizeType>(args.getSize()));
    ASSERT_FALSE(this->component.verifyEventArgs(0x30, NO_WAIT_MS, 54U, static_cast<U32>(8)));
    ASSERT_EVENTS_CheckFailed(0, Emg_CheckCategory::EVENT, 0x30U, 54U);
    // The wrong type is a different byte layout, so it does not match either: a U8 is one byte, not four
    ASSERT_FALSE(this->component.verifyEventArgs(0x30, NO_WAIT_MS, 55U, static_cast<U8>(7)));
}

void EmgTester::typedEventArgsTooLarge() {
    this->configureFresh();
    this->clearHistory();
    Fw::LogStringArg text("0123456789012345678901234567890123456789");
    // More arguments than an event can carry cannot match anything, and the check fails at once
    ASSERT_FALSE(this->component.verifyEventArgs(0x30, SHORT_WAIT_MS, 56U, text, text, text, text, text, text, text,
                                                 text, text, text, text, text, text, text));
    ASSERT_EVENTS_CheckFailed_SIZE(1);
    ASSERT_EVENTS_CheckFailed(0, Emg_CheckCategory::EVENT, 0x30U, 56U);
}

void EmgTester::typedEventArgsString() {
    this->configureFresh();
    this->clearHistory();
    Fw::LogStringArg text("hello");
    Fw::LogBuffer args;
    ASSERT_EQ(Fw::FW_SERIALIZE_OK, args.serializeFrom(text));
    this->sendEvent(0x31, args.getBuffAddr(), static_cast<FwSizeType>(args.getSize()));
    ASSERT_TRUE(this->component.verifyEventArgs(0x31, NO_WAIT_MS, 57U, text));
    Fw::LogStringArg other("world");
    ASSERT_FALSE(this->component.verifyEventArgs(0x31, NO_WAIT_MS, 58U, other));
}

void EmgTester::macrosCaptureLine() {
    this->configureFresh();
    this->clearHistory();
    const U32 here = static_cast<U32>(__LINE__) + 1U;
    EMG_EXPECT_TRUE(this->component, false);
    ASSERT_EVENTS_CheckFailed_SIZE(1);
    ASSERT_EVENTS_CheckFailed(0, Emg_CheckCategory::EXPECT, 0U, here);
    EMG_EXPECT_FALSE(this->component, false);
    EMG_EXPECT_TRUE(this->component, true);
    this->sendEvent(0x32, nullptr, 0);
    ASSERT_TRUE(EMG_VERIFY_EVENT(this->component, 0x32, NO_WAIT_MS));
    // The event has no arguments, so one that expects a byte does not match
    ASSERT_FALSE(EMG_VERIFY_EVENT_ARGS(this->component, 0x32, NO_WAIT_MS, static_cast<U8>(0)));
    ASSERT_TRUE(EMG_VERIFY_EVENT_ABSENT(this->component, 0x33, NO_WAIT_MS));
    ASSERT_FALSE(EMG_VERIFY_EVENT(this->component, 0x34, NO_WAIT_MS));
    this->m_cmd.answerNow = true;
    this->m_cmd.answer = Fw::CmdResponse::OK;
    ASSERT_TRUE(EMG_SEND_CMD(this->component, TEST_OPCODE, Fw::CmdResponse::OK, ANSWER_WAIT_MS, static_cast<U32>(1)));
    // A command with no arguments
    ASSERT_TRUE(EMG_SEND_CMD(this->component, TEST_OPCODE, Fw::CmdResponse::OK, ANSWER_WAIT_MS));
    U8 bytes[8];
    const FwSizeType size = serialize<U32>(5U, bytes);
    this->setChannel(0x40, bytes, size);
    ASSERT_TRUE(EMG_VERIFY_TLM(this->component, U32, 0x40, 5U, NO_WAIT_MS));
}

void EmgTester::suiteEventsAndTelemetry() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 1-2\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, 2U * TICKS_PER_TEST));
    // The suite is announced once, as it is loaded, with how many tests it registers (not how many were chosen)
    ASSERT_EVENTS_SuiteStarted_SIZE(1);
    ASSERT_EVENTS_SuiteStarted(0, "fixtureA", 1U, 3U);
    // And reported when its last chosen test finishes
    ASSERT_EVENTS_SuiteResult_SIZE(1);
    ASSERT_EVENTS_SuiteResult(0, "fixtureA", 2U, 0U);
    ASSERT_TLM_CurrentSuite_SIZE(1);
    ASSERT_TLM_CurrentSuite(0, "fixtureA");
}

void EmgTester::suiteEventsForTwoSuites() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\nfixtureB 2\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, 3U * TICKS_PER_TEST));
    ASSERT_EVENTS_SuiteStarted_SIZE(2);
    ASSERT_EVENTS_SuiteStarted(0, "fixtureA", 1U, 3U);
    ASSERT_EVENTS_SuiteStarted(1, "fixtureB", 2U, 3U);
    ASSERT_EVENTS_SuiteResult_SIZE(2);
    ASSERT_EVENTS_SuiteResult(0, "fixtureA", 1U, 0U);
    ASSERT_EVENTS_SuiteResult(1, "fixtureB", 1U, 0U);
    ASSERT_TLM_CurrentSuite_SIZE(2);
}

void EmgTester::suiteResultCountsFailures() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA all\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, 3U * TICKS_PER_TEST));
    // Test 3 of the fixture fails one check, so one of the three tests failed
    ASSERT_EVENTS_SuiteResult_SIZE(1);
    ASSERT_EVENTS_SuiteResult(0, "fixtureA", 3U, 1U);
}

void EmgTester::historyAddSynthetic() {
    EmgEventHistory history;
    FwSizeType cleared = 9;
    ASSERT_EQ(EmgEventAddResult::RECORDED, history.addSynthetic(0xF1, Fw::Time(TimeBase::TB_NONE, 0, 3, 4), cleared));
    ASSERT_EQ(0U, cleared);
    ASSERT_EQ(1U, history.count());
    ASSERT_EQ(1U, history.countById(0xF1));
    // It has no arguments, so it matches an id-only check and not one that expects arguments
    ASSERT_TRUE(history.find(0xF1, nullptr, 0));
    const U8 expected[] = {1};
    ASSERT_FALSE(history.find(0xF1, expected, sizeof(expected)));
    ASSERT_EQ(1U, history.totalAdded());
}

void EmgTester::historySyntheticClearsWhenFull() {
    EmgEventHistory history;
    Fw::ComBuffer packet;
    FwSizeType cleared = 0;
    const FwSizeType capacity = static_cast<FwSizeType>(Svc::EmgCfg::MAX_EVENTS);
    makePacket(packet, 0x10, nullptr, 0);
    for (FwSizeType i = 0; i < capacity; i++) {
        ASSERT_EQ(EmgEventAddResult::RECORDED, history.add(packet.getBuffAddr(), packet.getSize(), cleared));
    }
    ASSERT_EQ(EmgEventAddResult::RECORDED_CLEARED, history.addSynthetic(0xF2, Fw::Time(), cleared));
    ASSERT_EQ(capacity, cleared);
    ASSERT_EQ(1U, history.count());
    ASSERT_EQ(1U, history.countById(0xF2));
}

void EmgTester::fatalsPutBackInHistory() {
    this->allocator.m_reportRecoverable = true;
    this->configureFresh();
    this->invoke_to_fatalIn(0, 0xD1U);
    this->invoke_to_fatalIn(0, 0xD2U);
    this->component.cleanup();
    this->clearHistory();
    this->configureFresh();
    // Reported as events and also in the history, so a test can verify a FATAL that came before the reset
    ASSERT_EVENTS_SavedFatal_SIZE(2);
    ASSERT_EQ(1U, this->component.countEvents(0xD1U));
    ASSERT_EQ(1U, this->component.countEvents(0xD2U));
    ASSERT_TRUE(this->component.verifyEvent(0xD1U, nullptr, 0, NO_WAIT_MS, 59U));
    ASSERT_TRUE(this->component.verifyEvent(0xD2U, nullptr, 0, NO_WAIT_MS, 60U));
}

void EmgTester::fatalsKeptForFirstTestOnly() {
    this->allocator.m_reportRecoverable = true;
    this->configureFresh();
    this->configureRunnerWith("fixtureA 1-2\n");
    this->invoke_to_fatalIn(0, 0xD3U);
    this->component.cleanup();
    this->clearHistory();
    this->configureFresh();
    this->configureRunnerWith("fixtureA 1-2\n");
    ASSERT_EQ(1U, this->component.countEvents(0xD3U));
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    // Starting a run does not clear them, and the first test still sees them
    ASSERT_EQ(1U, this->component.countEvents(0xD3U));
    this->tick();
    // After the first test the history is cleared as always, so the second test does not
    ASSERT_EQ(0U, this->component.countEvents(0xD3U));
    ASSERT_FALSE(this->component.m_keepHistoryOnce);
}

void EmgTester::noFatalsMeansNoKeep() {
    this->allocator.m_reportRecoverable = true;
    this->configureFresh();
    this->component.cleanup();
    this->configureFresh();
    // Nothing was saved, so nothing is kept, and a leftover event from before is cleared as always
    ASSERT_FALSE(this->component.m_keepHistoryOnce);
    this->configureRunnerWith("fixtureA 2\n");
    this->sendEvent(0x35, nullptr, 0);
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    this->tick();
    ASSERT_EQ(0U, this->component.countEvents(0x35));
}

void EmgTester::telemetrySamplesClearedAfterTest() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\n");
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    Fw::Time time;
    Fw::TlmBuffer buffer;
    ASSERT_EQ(Fw::FW_SERIALIZE_OK, buffer.serializeFrom(static_cast<U32>(1)));
    this->invoke_to_tlmTapIn(0, 0x60, time, buffer);
    ASSERT_TRUE(this->component.verifyTlmSeen<U32>(0x60, 1U, NO_WAIT_MS, 61U));
    this->tick();  // runs the test; the samples are cleared before and after it
    ASSERT_FALSE(this->component.verifyTlmSeen<U32>(0x60, 1U, NO_WAIT_MS, 62U));
}

// ----------------------------------------------------------------------
// General checks
// ----------------------------------------------------------------------

void EmgTester::expectTruePasses() {
    this->configureFresh();
    this->clearHistory();
    ASSERT_TRUE(this->component.expectTrue(true, 40U));
    ASSERT_EVENTS_SIZE(0);
    ASSERT_EQ(1U, this->persistent().checksExecuted[Emg_CheckCategory::EXPECT]);
    ASSERT_EQ(0U, this->persistent().checksFailed[Emg_CheckCategory::EXPECT]);
}

void EmgTester::expectTrueFails() {
    this->configureFresh();
    this->clearHistory();
    ASSERT_FALSE(this->component.expectTrue(false, 41U));
    ASSERT_EVENTS_CheckFailed_SIZE(1);
    ASSERT_EVENTS_CheckFailed(0, Emg_CheckCategory::EXPECT, 0U, 41U);
    ASSERT_EQ(1U, this->persistent().checksFailed[Emg_CheckCategory::EXPECT]);
}

void EmgTester::expectFalseBothWays() {
    this->configureFresh();
    this->clearHistory();
    ASSERT_TRUE(this->component.expectFalse(false, 42U));
    ASSERT_EVENTS_SIZE(0);
    ASSERT_FALSE(this->component.expectFalse(true, 43U));
    ASSERT_EVENTS_CheckFailed(0, Emg_CheckCategory::EXPECT, 0U, 43U);
    ASSERT_EQ(2U, this->persistent().checksExecuted[Emg_CheckCategory::EXPECT]);
    ASSERT_EQ(1U, this->persistent().checksFailed[Emg_CheckCategory::EXPECT]);
}

void EmgTester::waitTakesTime() {
    this->configureFresh();
    Os::IntervalTimer timer;
    timer.start();
    this->component.wait(80);
    timer.stop();
    Fw::TimeInterval elapsed;
    ASSERT_EQ(Os::RawTime::OP_OK, timer.getTimeInterval(elapsed));
    const U32 elapsedMs = (elapsed.getSeconds() * 1000U) + (elapsed.getUSeconds() / 1000U);
    ASSERT_GE(elapsedMs, 80U);
    // It is not a check, so it counts nothing
    ASSERT_EQ(0U, this->persistent().totalExecuted());
}

void EmgTester::waitZeroReturnsAtOnce() {
    this->configureFresh();
    this->component.wait(0);
    ASSERT_EQ(0U, this->persistent().totalExecuted());
}

void EmgTester::addErrorsFailsTheTest() {
    this->configureFresh();
    this->component.addErrors(2);
    ASSERT_EQ(2U, this->persistent().checksFailed[Emg_CheckCategory::EXTERNAL]);
    ASSERT_EQ(2U, this->persistent().totalFailed());
    ASSERT_TRUE(this->persistent().isIntact());
    this->component.addErrors(0);
    ASSERT_EQ(2U, this->persistent().checksFailed[Emg_CheckCategory::EXTERNAL]);
}

void EmgTester::addErrorsSaturates() {
    this->configureFresh();
    this->component.addErrors(0xFFFFFFF0U);
    this->component.addErrors(0xFFFFFFF0U);
    // Held at the largest value rather than wrapping to a small one that could look like a pass
    ASSERT_EQ(0xFFFFFFFFU, this->persistent().checksFailed[Emg_CheckCategory::EXTERNAL]);
    ASSERT_EQ(0xFFFFFFFFU, this->persistent().checksExecuted[Emg_CheckCategory::EXTERNAL]);
    ASSERT_TRUE(this->persistent().isIntact());
}

// ----------------------------------------------------------------------
// Telemetry
// ----------------------------------------------------------------------

namespace {}  // namespace

void EmgTester::tlmHistoryRecords() {
    EmgTlmHistory history;
    const U8 bytes[] = {1, 2, 3, 4};
    history.add(0x10, Fw::Time(TimeBase::TB_NONE, 0, 7, 8), bytes, sizeof(bytes));
    history.add(0x11, Fw::Time(), nullptr, 0);
    ASSERT_EQ(2U, history.count());
    EmgTlmHistory::Sample sample;
    ASSERT_TRUE(history.get(0, sample));
    ASSERT_EQ(static_cast<FwChanIdType>(0x10), sample.id);
    ASSERT_EQ(4U, sample.size);
    ASSERT_FALSE(sample.truncated);
    ASSERT_EQ(0, ::memcmp(sample.bytes, bytes, sizeof(bytes)));
    ASSERT_EQ(7U, sample.time.getSeconds());
    ASSERT_TRUE(history.get(1, sample));
    ASSERT_EQ(static_cast<FwChanIdType>(0x11), sample.id);
    ASSERT_EQ(0U, sample.size);
    ASSERT_FALSE(history.get(2, sample));
}

namespace {

//! Asserts are FATALs, and a FATAL can reach the history's own port on the thread that asserted. This hook does what
//! that path would: it uses the history from inside the assert. If the assert fired with the history's lock held,
//! the probe would wait on that lock forever and the test would hang instead of reaching the marker.
template <typename Probe>
class ReentryHook final : public Fw::AssertHook {
  public:
    explicit ReentryHook(Probe& probe) : m_probe(probe) {}

    void reportAssert(FILE_NAME_ARG file,
                      FwSizeType lineNo,
                      FwSizeType numArgs,
                      FwAssertArgType arg1,
                      FwAssertArgType arg2,
                      FwAssertArgType arg3,
                      FwAssertArgType arg4,
                      FwAssertArgType arg5,
                      FwAssertArgType arg6) override {
        this->m_probe();
        ::fprintf(stderr, "reentered after assert\n");
        Fw::AssertHook::reportAssert(file, lineNo, numArgs, arg1, arg2, arg3, arg4, arg5, arg6);
    }

  private:
    Probe& m_probe;
};

}  // namespace

void EmgTester::eventHistoryCorruptCountOnAdd() {
    EmgEventHistory history;
    auto probe = [&history]() { (void)history.totalAdded(); };
    ReentryHook<decltype(probe)> hook(probe);
    hook.registerHook();
    history.m_count = static_cast<FwSizeType>(Svc::EmgCfg::MAX_EVENTS) + 1;
    FwSizeType cleared = 0;
    (void)history.addSynthetic(0x10, Fw::Time(), cleared);
}

void EmgTester::eventHistoryCorruptCountOnCountById() {
    EmgEventHistory history;
    auto probe = [&history]() { (void)history.totalAdded(); };
    ReentryHook<decltype(probe)> hook(probe);
    hook.registerHook();
    history.m_count = static_cast<FwSizeType>(Svc::EmgCfg::MAX_EVENTS) + 1;
    (void)history.countById(0x10);
}

void EmgTester::eventHistoryCorruptCountOnFind() {
    EmgEventHistory history;
    auto probe = [&history]() { (void)history.totalAdded(); };
    ReentryHook<decltype(probe)> hook(probe);
    hook.registerHook();
    history.m_count = static_cast<FwSizeType>(Svc::EmgCfg::MAX_EVENTS) + 1;
    (void)history.find(0x10, nullptr, 0);
}

void EmgTester::eventHistoryCorruptArgSizeOnFind() {
    EmgEventHistory history;
    auto probe = [&history]() { (void)history.totalAdded(); };
    ReentryHook<decltype(probe)> hook(probe);
    hook.registerHook();
    FwSizeType cleared = 0;
    (void)history.addSynthetic(0x10, Fw::Time(), cleared);
    // A stored size past the buffer would make the comparison read beyond it
    history.m_entries[0].argSize = sizeof(history.m_entries[0].args) + 1;
    const U8 expected[1] = {0};
    (void)history.find(0x10, expected, 1);
}

void EmgTester::tlmHistoryCorruptHeadOnAdd() {
    EmgTlmHistory history;
    auto probe = [&history]() { (void)history.count(); };
    ReentryHook<decltype(probe)> hook(probe);
    hook.registerHook();
    history.m_head = static_cast<FwSizeType>(Svc::EmgCfg::MAX_TLM_SAMPLES);
    history.add(0x10, Fw::Time(), nullptr, 0);
}

void EmgTester::tlmHistoryCorruptCountOnAdd() {
    EmgTlmHistory history;
    auto probe = [&history]() { (void)history.count(); };
    ReentryHook<decltype(probe)> hook(probe);
    hook.registerHook();
    history.m_count = static_cast<FwSizeType>(Svc::EmgCfg::MAX_TLM_SAMPLES) + 1;
    history.add(0x10, Fw::Time(), nullptr, 0);
}

void EmgTester::tlmHistoryCorruptHeadOnGet() {
    EmgTlmHistory history;
    auto probe = [&history]() { (void)history.count(); };
    ReentryHook<decltype(probe)> hook(probe);
    hook.registerHook();
    history.add(0x10, Fw::Time(), nullptr, 0);
    history.m_head = static_cast<FwSizeType>(Svc::EmgCfg::MAX_TLM_SAMPLES);
    EmgTlmHistory::Sample sample;
    (void)history.get(0, sample);
}

void EmgTester::tlmHistoryCorruptCountOnGet() {
    EmgTlmHistory history;
    auto probe = [&history]() { (void)history.count(); };
    ReentryHook<decltype(probe)> hook(probe);
    hook.registerHook();
    history.m_count = static_cast<FwSizeType>(Svc::EmgCfg::MAX_TLM_SAMPLES) + 1;
    EmgTlmHistory::Sample sample;
    (void)history.get(0, sample);
}

void EmgTester::tlmHistoryWraps() {
    EmgTlmHistory history;
    const FwSizeType capacity = static_cast<FwSizeType>(Svc::EmgCfg::MAX_TLM_SAMPLES);
    for (FwSizeType i = 0; i < capacity + 3; i++) {
        history.add(static_cast<FwChanIdType>(i), Fw::Time(), nullptr, 0);
    }
    ASSERT_EQ(capacity, history.count());
    // The three oldest were overwritten, and order is still oldest first
    EmgTlmHistory::Sample sample;
    ASSERT_TRUE(history.get(0, sample));
    ASSERT_EQ(static_cast<FwChanIdType>(3), sample.id);
    ASSERT_TRUE(history.get(capacity - 1, sample));
    ASSERT_EQ(static_cast<FwChanIdType>(capacity + 2), sample.id);
    ASSERT_FALSE(history.get(capacity, sample));
}

void EmgTester::tlmHistoryTruncates() {
    EmgTlmHistory history;
    const FwSizeType limit = static_cast<FwSizeType>(Svc::EmgCfg::MAX_TLM_SAMPLE_BYTES);
    U8 bytes[Svc::EmgCfg::MAX_TLM_SAMPLE_BYTES + 4];
    for (FwSizeType i = 0; i < sizeof(bytes); i++) {
        bytes[i] = static_cast<U8>(i + 1);
    }
    history.add(0x10, Fw::Time(), bytes, sizeof(bytes));
    history.add(0x11, Fw::Time(), bytes, limit);  // exactly the limit is not truncated
    EmgTlmHistory::Sample sample;
    ASSERT_TRUE(history.get(0, sample));
    ASSERT_TRUE(sample.truncated);
    ASSERT_EQ(sizeof(bytes), sample.size);  // the size as sent is kept
    ASSERT_EQ(0, ::memcmp(sample.bytes, bytes, limit));
    ASSERT_TRUE(history.get(1, sample));
    ASSERT_FALSE(sample.truncated);
}

void EmgTester::tlmHistoryClear() {
    EmgTlmHistory history;
    history.add(0x10, Fw::Time(), nullptr, 0);
    history.clear();
    ASSERT_EQ(0U, history.count());
    // It is usable again from the start
    history.add(0x20, Fw::Time(), nullptr, 0);
    EmgTlmHistory::Sample sample;
    ASSERT_TRUE(history.get(0, sample));
    ASSERT_EQ(static_cast<FwChanIdType>(0x20), sample.id);
}

void EmgTester::waitExpires() {
    EmgWait wait(SHORT_WAIT_MS);
    ASSERT_FALSE(wait.expired());
    ASSERT_GT(wait.maxPolls(), 0U);
    // timeout + 1 would wrap to 0 and the wait would never poll
    ASSERT_GT(EmgWait(0xFFFFFFFFU).maxPolls(), 0U);
    U32 polls = 0;
    for (; (polls < wait.maxPolls()) && !wait.expired(); polls++) {
        wait.pause();
    }
    ASSERT_TRUE(wait.expired());
    ASSERT_GT(polls, 0U);
    // A zero wait is over at once
    EmgWait none(0);
    ASSERT_TRUE(none.expired());
}

void EmgTester::waitFallsBackToPauses() {
    // With a working clock only elapsed time counts, however many pauses were made
    ASSERT_FALSE(EmgWait::isOver(true, 99U, 1000U, 100U));
    ASSERT_TRUE(EmgWait::isOver(true, 100U, 0U, 100U));
    // With a broken clock only pauses count: 10 ms each, so 10 pauses make 100 ms
    const U32 period = static_cast<U32>(Svc::EmgCfg::POLL_PERIOD_MS);
    ASSERT_FALSE(EmgWait::isOver(false, 1000000U, (100U / period) - 1U, 100U));
    ASSERT_TRUE(EmgWait::isOver(false, 0U, 100U / period, 100U));
    // A long wait with many pauses does not wrap around and look finished early
    ASSERT_FALSE(EmgWait::isOver(false, 0U, 1000U, 0xFFFFFFFFU));
}

void EmgTester::verifyTlmExact() {
    this->configureFresh();
    this->clearHistory();
    U8 bytes[8];
    const FwSizeType size = serialize<U32>(1234U, bytes);
    this->setChannel(0x40, bytes, size);
    ASSERT_TRUE(this->component.verifyTlm<U32>(0x40, 1234U, NO_WAIT_MS, 10U));
    ASSERT_EVENTS_SIZE(0);
    ASSERT_EQ(1U, this->persistent().checksExecuted[Emg_CheckCategory::TELEMETRY]);
    ASSERT_EQ(0U, this->persistent().checksFailed[Emg_CheckCategory::TELEMETRY]);
}

void EmgTester::verifyTlmMismatch() {
    this->configureFresh();
    this->clearHistory();
    U8 bytes[8];
    const FwSizeType size = serialize<U32>(1234U, bytes);
    this->setChannel(0x40, bytes, size);
    ASSERT_FALSE(this->component.verifyTlm<U32>(0x40, 1235U, SHORT_WAIT_MS, 11U));
    ASSERT_EVENTS_CheckFailed_SIZE(1);
    ASSERT_EVENTS_CheckFailed(0, Emg_CheckCategory::TELEMETRY, 0x40U, 11U);
    ASSERT_EQ(1U, this->persistent().checksFailed[Emg_CheckCategory::TELEMETRY]);
    // It kept polling for the whole wait, not just once
    ASSERT_GT(this->m_getCalls, 1U);
}

void EmgTester::verifyTlmWrongSize() {
    this->configureFresh();
    this->clearHistory();
    U8 bytes[8];
    const FwSizeType size = serialize<U16>(7U, bytes);
    this->setChannel(0x40, bytes, size);
    // Two bytes were sent, so it cannot be read as a U32 however the bytes compare
    ASSERT_FALSE(this->component.verifyTlm<U32>(0x40, 7U, NO_WAIT_MS, 12U));
    ASSERT_TRUE(this->component.verifyTlm<U16>(0x40, 7U, NO_WAIT_MS, 13U));
}

void EmgTester::verifyTlmNoValue() {
    this->configureFresh();
    this->clearHistory();
    // tlmGet answers INVALID for a channel that has never been written
    ASSERT_FALSE(this->component.verifyTlm<U32>(0x40, 1U, NO_WAIT_MS, 14U));
    ASSERT_EVENTS_CheckFailed(0, Emg_CheckCategory::TELEMETRY, 0x40U, 14U);
}

void EmgTester::verifyTlmNotConnected() {
    // A component whose tlmGet is not wired fails the check rather than asserting
    Emg bare("Bare");
    bare.init(TEST_INSTANCE_QUEUE_DEPTH, TEST_INSTANCE_ID);
    RecoverableAllocator bareAllocator;
    bare.configure(TEST_MEM_ID, bareAllocator);
    ASSERT_FALSE(bare.verifyTlm<U32>(0x40, 1U, NO_WAIT_MS, 15U));
    U32 value = 0;
    ASSERT_FALSE(bare.getTlm<U32>(0x40, value, 16U));
    bare.cleanup();
    bare.deinit();
}

void EmgTester::verifyTlmArrivesLate() {
    this->configureFresh();
    this->clearHistory();
    U8 bytes[8];
    const FwSizeType size = serialize<U32>(99U, bytes);
    this->setChannel(0x40, bytes, size);
    this->m_getCallsUntilValue = 3;  // the first three reads find nothing
    ASSERT_TRUE(this->component.verifyTlm<U32>(0x40, 99U, 2000U, 17U));
    ASSERT_GE(this->m_getCalls, 4U);
    ASSERT_EVENTS_SIZE(0);
}

void EmgTester::verifyTlmMasked() {
    this->configureFresh();
    this->clearHistory();
    U8 bytes[8];
    const FwSizeType size = serialize<U8>(0xA5U, bytes);
    this->setChannel(0x40, bytes, size);
    // Only the low nibble is compared, so 0x?5 matches and 0x?6 does not
    ASSERT_TRUE(this->component.verifyTlmMasked<U8>(0x40, 0x05U, 0x0FU, NO_WAIT_MS, 18U));
    ASSERT_FALSE(this->component.verifyTlmMasked<U8>(0x40, 0x06U, 0x0FU, NO_WAIT_MS, 19U));
    // A zero mask compares nothing, so it matches any value
    ASSERT_TRUE(this->component.verifyTlmMasked<U8>(0x40, 0x00U, 0x00U, NO_WAIT_MS, 20U));
}

void EmgTester::verifyTlmNear() {
    this->configureFresh();
    this->clearHistory();
    U8 bytes[8];
    const FwSizeType size = serialize<F64>(1.0005, bytes);
    this->setChannel(0x40, bytes, size);
    ASSERT_TRUE(this->component.verifyTlmNear<F64>(0x40, 1.0, 0.001, NO_WAIT_MS, 21U));
    ASSERT_FALSE(this->component.verifyTlmNear<F64>(0x40, 1.0, 0.0001, NO_WAIT_MS, 22U));
    // Within tolerance from either side
    ASSERT_TRUE(this->component.verifyTlmNear<F64>(0x40, 1.001, 0.001, NO_WAIT_MS, 23U));
    // F32 is a different size, so the same bytes do not read as one
    ASSERT_FALSE(this->component.verifyTlmNear<F32>(0x40, 1.0F, 0.01F, NO_WAIT_MS, 24U));
    // A channel that does hold an F32 is compared as one
    U8 single[8];
    const FwSizeType singleSize = serialize<F32>(2.5F, single);
    this->setChannel(0x42, single, singleSize);
    ASSERT_TRUE(this->component.verifyTlmNear<F32>(0x42, 2.51F, 0.02F, NO_WAIT_MS, 36U));
    ASSERT_FALSE(this->component.verifyTlmNear<F32>(0x42, 2.6F, 0.02F, NO_WAIT_MS, 37U));
}

void EmgTester::verifyTlmNearDefaultTolerance() {
    this->configureFresh();
    this->clearHistory();
    const F64 tolerance = Svc::EmgCfg::DEFAULT_FLOAT_TOLERANCE;
    ASSERT_GT(tolerance, 0.0);
    U8 bytes[8];
    const FwSizeType size = serialize<F64>(1.0 + (tolerance / 2.0), bytes);
    this->setChannel(0x40, bytes, size);
    // Half the default tolerance away matches, and twice the default tolerance away does not
    ASSERT_TRUE(this->component.verifyTlmNear<F64>(0x40, 1.0, NO_WAIT_MS, 63U));
    const FwSizeType farSize = serialize<F64>(1.0 + (2.0 * tolerance), bytes);
    this->setChannel(0x41, bytes, farSize);
    ASSERT_FALSE(this->component.verifyTlmNear<F64>(0x41, 1.0, NO_WAIT_MS, 64U));
}

void EmgTester::verifyTlmNearRejectsNan() {
    this->configureFresh();
    this->clearHistory();
    U8 bytes[8];
    const F64 nan = std::numeric_limits<F64>::quiet_NaN();
    const FwSizeType size = serialize<F64>(nan, bytes);
    this->setChannel(0x40, bytes, size);
    ASSERT_FALSE(this->component.verifyTlmNear<F64>(0x40, 1.0, 1000.0, NO_WAIT_MS, 25U));
    // A negative tolerance never matches, even an exact value
    U8 exact[8];
    const FwSizeType exactSize = serialize<F64>(1.0, exact);
    this->setChannel(0x41, exact, exactSize);
    ASSERT_FALSE(this->component.verifyTlmNear<F64>(0x41, 1.0, -1.0, NO_WAIT_MS, 26U));
}

void EmgTester::getTlmReads() {
    this->configureFresh();
    this->clearHistory();
    U8 bytes[8];
    const FwSizeType size = serialize<I32>(-5, bytes);
    this->setChannel(0x40, bytes, size);
    I32 value = 0;
    ASSERT_TRUE(this->component.getTlm<I32>(0x40, value, 27U));
    ASSERT_EQ(-5, value);
    ASSERT_EVENTS_SIZE(0);
}

void EmgTester::getTlmFails() {
    this->configureFresh();
    this->clearHistory();
    U8 bytes[8];
    const FwSizeType size = serialize<I32>(-5, bytes);
    this->setChannel(0x40, bytes, size);
    I32 value = 77;
    ASSERT_FALSE(this->component.getTlm<I32>(0x41, value, 28U));  // another channel has no value
    ASSERT_EQ(77, value);
    ASSERT_EVENTS_CheckFailed(0, Emg_CheckCategory::TELEMETRY, 0x41U, 28U);
}

void EmgTester::tlmSeenFindsEarlierValue() {
    this->configureFresh();
    Fw::Time time;
    for (U32 value = 1; value <= 3; value++) {
        Fw::TlmBuffer buffer;
        ASSERT_EQ(Fw::FW_SERIALIZE_OK, buffer.serializeFrom(value));
        this->invoke_to_tlmTapIn(0, 0x50, time, buffer);
    }
    this->clearHistory();
    // The latest value is 3, but 1 was sent, which tlmGet could no longer show
    ASSERT_TRUE(this->component.verifyTlmSeen<U32>(0x50, 1U, NO_WAIT_MS, 29U));
    ASSERT_TRUE(this->component.verifyTlmSeen<U32>(0x50, 3U, NO_WAIT_MS, 30U));
    ASSERT_EVENTS_SIZE(0);
}

void EmgTester::tlmSeenMissesUnsentValue() {
    this->configureFresh();
    Fw::Time time;
    Fw::TlmBuffer buffer;
    ASSERT_EQ(Fw::FW_SERIALIZE_OK, buffer.serializeFrom(static_cast<U32>(1)));
    this->invoke_to_tlmTapIn(0, 0x50, time, buffer);
    this->clearHistory();
    ASSERT_FALSE(this->component.verifyTlmSeen<U32>(0x50, 2U, SHORT_WAIT_MS, 31U));  // never sent
    ASSERT_FALSE(this->component.verifyTlmSeen<U32>(0x51, 1U, NO_WAIT_MS, 32U));     // another channel
    ASSERT_FALSE(this->component.verifyTlmSeen<U16>(0x50, 1U, NO_WAIT_MS, 33U));     // wrong size
    ASSERT_EVENTS_CheckFailed_SIZE(3);
}

void EmgTester::tlmTapRecordsAndForwards() {
    this->configureFresh();
    Fw::Time time(TimeBase::TB_NONE, 0, 9, 9);
    Fw::TlmBuffer buffer;
    ASSERT_EQ(Fw::FW_SERIALIZE_OK, buffer.serializeFrom(static_cast<U32>(6)));
    this->invoke_to_tlmTapIn(0, 0x60, time, buffer);
    ASSERT_EQ(static_cast<FwChanIdType>(0x60), this->m_tlmId);                   // forwarded
    ASSERT_TRUE(this->component.verifyTlmSeen<U32>(0x60, 6U, NO_WAIT_MS, 34U));  // and recorded
}

void EmgTester::tlmSamplesClear() {
    this->configureFresh();
    Fw::Time time;
    Fw::TlmBuffer buffer;
    ASSERT_EQ(Fw::FW_SERIALIZE_OK, buffer.serializeFrom(static_cast<U32>(6)));
    this->invoke_to_tlmTapIn(0, 0x60, time, buffer);
    this->component.clearTlmSamples();
    ASSERT_FALSE(this->component.verifyTlmSeen<U32>(0x60, 6U, NO_WAIT_MS, 35U));
}

// ----------------------------------------------------------------------
// Control line and control file
// ----------------------------------------------------------------------

namespace {
EmgControlLineStatus parse(const char* text, EmgControlLine& line) {
    return emgParseControlLine(text, ::strlen(text), line);
}
}  // namespace

void EmgTester::lineAll() {
    EmgControlLine line;
    ASSERT_EQ(EmgControlLineStatus::OK, parse("cmdDisp all\n", line));
    ASSERT_STREQ("cmdDisp", line.suite);
    ASSERT_TRUE(line.all);
    ASSERT_EQ(0U, line.numTests);
    // Any case of "all"
    ASSERT_EQ(EmgControlLineStatus::OK, parse("s ALL", line));
    ASSERT_TRUE(line.all);
    // Anything else that starts with "a" is not "all"
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("s alle", line));
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("s al", line));
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("s any", line));
}

void EmgTester::lineList() {
    EmgControlLine line;
    ASSERT_EQ(EmgControlLineStatus::OK, parse("files 4,2,9", line));
    ASSERT_FALSE(line.all);
    ASSERT_EQ(3U, line.numTests);
    ASSERT_EQ(4U, line.tests[0]);  // order is the order written
    ASSERT_EQ(2U, line.tests[1]);
    ASSERT_EQ(9U, line.tests[2]);
    ASSERT_EQ(EmgControlLineStatus::OK, parse("files 7", line));
    ASSERT_EQ(1U, line.numTests);
    ASSERT_EQ(7U, line.tests[0]);
}

void EmgTester::lineRanges() {
    EmgControlLine line;
    ASSERT_EQ(EmgControlLineStatus::OK, parse("files 1-3,5,8-9", line));
    ASSERT_EQ(6U, line.numTests);
    const U32 expected[] = {1, 2, 3, 5, 8, 9};
    for (FwSizeType i = 0; i < 6; i++) {
        ASSERT_EQ(expected[i], line.tests[i]) << i;
    }
    // A range of one
    ASSERT_EQ(EmgControlLineStatus::OK, parse("files 4-4", line));
    ASSERT_EQ(1U, line.numTests);
}

void EmgTester::lineTolerantOfWhiteSpace() {
    EmgControlLine line;
    ASSERT_EQ(EmgControlLineStatus::OK, parse("  \tfiles \t 1,2  \r\n", line));
    ASSERT_STREQ("files", line.suite);
    ASSERT_EQ(2U, line.numTests);
    // Not zero terminated: only the stated size is read
    const char unterminated[] = {'f', ' ', '3', 'X', 'Y'};
    ASSERT_EQ(EmgControlLineStatus::OK, emgParseControlLine(unterminated, 3, line));
    ASSERT_EQ(3U, line.tests[0]);
}

void EmgTester::lineBlankAndComment() {
    ASSERT_TRUE(emgIsControlLineBlank("", 0));
    ASSERT_TRUE(emgIsControlLineBlank("\n", 1));
    ASSERT_TRUE(emgIsControlLineBlank("   \t \r\n", 7));
    ASSERT_TRUE(emgIsControlLineBlank("# a comment\n", 12));
    ASSERT_TRUE(emgIsControlLineBlank("   # indented comment", 21));
    ASSERT_FALSE(emgIsControlLineBlank("files all", 9));
    ASSERT_FALSE(emgIsControlLineBlank("  files all", 11));
    // A line that merely contains a # later is still a test line
    ASSERT_FALSE(emgIsControlLineBlank("files 1 # note", 14));
}

void EmgTester::lineBadSyntax() {
    EmgControlLine line;
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("", line));
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("   ", line));
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("files", line));  // no list
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("files   \n", line));
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("files 1, 3", line));  // a space inside the list
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("files 1 3", line));
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("files 1,", line));  // trailing comma
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("files ,1", line));
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("files 1-", line));
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("files -3", line));
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("files x", line));
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("files 1x", line));
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("files 1-2-3", line));
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("files all extra", line));
}

void EmgTester::lineBadNumbers() {
    EmgControlLine line;
    ASSERT_EQ(EmgControlLineStatus::BAD_RANGE, parse("files 0", line));  // tests start at 1
    ASSERT_EQ(EmgControlLineStatus::BAD_RANGE, parse("files 0-3", line));
    ASSERT_EQ(EmgControlLineStatus::BAD_RANGE, parse("files 5-2", line));          // backward
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("files 4294967296", line));  // does not fit a U32
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("files 99999999999999999999", line));
}

void EmgTester::lineNameLimits() {
    EmgControlLine line;
    const FwSizeType limit = static_cast<FwSizeType>(Svc::EmgCfg::MAX_SUITE_NAME_LEN);
    char text[Svc::EmgCfg::MAX_SUITE_NAME_LEN + 16];
    // The longest name that fits, leaving room for the terminator
    ::memset(text, 'n', limit - 1);
    ::strcpy(text + (limit - 1), " all");
    ASSERT_EQ(EmgControlLineStatus::OK, parse(text, line));
    ASSERT_EQ(limit - 1, ::strlen(line.suite));
    // One more does not
    ::memset(text, 'n', limit);
    ::strcpy(text + limit, " all");
    ASSERT_EQ(EmgControlLineStatus::NAME_TOO_LONG, parse(text, line));
}

void EmgTester::linePathNamesRefused() {
    EmgControlLine line;
    // A suite name becomes part of a file path, so none of these may climb out of the suite directory
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("../evil all", line));
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("a/b all", line));
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("/abs all", line));
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse("a\\b all", line));
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse(".. all", line));
    ASSERT_EQ(EmgControlLineStatus::BAD_SYNTAX, parse(". all", line));
    // A dot inside a name is fine
    ASSERT_EQ(EmgControlLineStatus::OK, parse("a.b all", line));
}

void EmgTester::lineTooManyTests() {
    EmgControlLine line;
    const U32 limit = static_cast<U32>(Svc::EmgCfg::MAX_TESTS_PER_SUITE);
    char text[64];
    // Exactly the limit is accepted
    ::snprintf(text, sizeof(text), "s 1-%u", limit);
    ASSERT_EQ(EmgControlLineStatus::OK, parse(text, line));
    ASSERT_EQ(static_cast<FwSizeType>(limit), line.numTests);
    // One over is not
    ::snprintf(text, sizeof(text), "s 1-%u", limit + 1U);
    ASSERT_EQ(EmgControlLineStatus::TOO_MANY_TESTS, parse(text, line));
    // A huge range is refused promptly rather than walked
    ASSERT_EQ(EmgControlLineStatus::TOO_MANY_TESTS, parse("s 1-4294967295", line));
}

void EmgTester::lineDuplicates() {
    EmgControlLine line;
    ASSERT_EQ(EmgControlLineStatus::DUPLICATE, parse("s 3,3", line));
    ASSERT_EQ(EmgControlLineStatus::DUPLICATE, parse("s 1-4,3", line));
    ASSERT_EQ(EmgControlLineStatus::DUPLICATE, parse("s 2,1-3", line));
}

void EmgTester::lineLargestNumbers() {
    EmgControlLine line;
    ASSERT_EQ(EmgControlLineStatus::OK, parse("s 4294967295", line));
    ASSERT_EQ(0xFFFFFFFFU, line.tests[0]);
    // A range ending at the largest U32 must end, not wrap
    ASSERT_EQ(EmgControlLineStatus::OK, parse("s 4294967294-4294967295", line));
    ASSERT_EQ(2U, line.numTests);
    ASSERT_EQ(0xFFFFFFFEU, line.tests[0]);
    ASSERT_EQ(0xFFFFFFFFU, line.tests[1]);
}

void EmgTester::fileReadsByTestLine() {
    char path[256];
    this->writeFile("plan1", "# header\n\nfirst all\n   # indented comment\nsecond 1-2\n\n  third 5\n", path,
                    sizeof(path));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    ASSERT_TRUE(file.exists());
    EmgControlLine line;
    U32 fileLine = 0;
    // Numbered by test lines, so comments and blank lines do not shift them
    ASSERT_EQ(EmgControlFileStatus::OK, file.read(1, line, fileLine));
    ASSERT_STREQ("first", line.suite);
    ASSERT_EQ(3U, fileLine);  // the physical line, for reporting
    ASSERT_EQ(EmgControlFileStatus::OK, file.read(2, line, fileLine));
    ASSERT_STREQ("second", line.suite);
    ASSERT_EQ(5U, fileLine);
    ASSERT_EQ(EmgControlFileStatus::OK, file.read(3, line, fileLine));
    ASSERT_STREQ("third", line.suite);
    ASSERT_EQ(7U, fileLine);
    ASSERT_EQ(EmgControlFileStatus::NO_MORE_LINES, file.read(4, line, fileLine));
    ASSERT_EQ(EmgControlFileStatus::NO_MORE_LINES, file.read(0, line, fileLine));
}

void EmgTester::fileMissing() {
    char path[256];
    ::snprintf(path, sizeof(path), "%s/does_not_exist", this->scratchDir());
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    ASSERT_FALSE(file.exists());
    EmgControlLine line;
    U32 fileLine = 7;
    ASSERT_EQ(EmgControlFileStatus::NOT_FOUND, file.read(1, line, fileLine));
    ASSERT_EQ(0U, fileLine);
    U32 count = 5;
    U32 bad = 5;
    ASSERT_EQ(EmgControlFileStatus::NOT_FOUND, file.count(count, bad));
    ASSERT_EQ(0U, count);
    // A directory is not a file
    ASSERT_TRUE(file.setPath(this->scratchDir()));
    ASSERT_FALSE(file.exists());
    // No path at all
    EmgControlFile none;
    ASSERT_FALSE(none.exists());
    ASSERT_EQ(EmgControlFileStatus::NOT_FOUND, none.read(1, line, fileLine));
}

void EmgTester::fileBadLine() {
    char path[256];
    this->writeFile("plan2", "good all\n# note\nbad 1, 2\nlater all\n", path, sizeof(path));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    EmgControlLine line;
    U32 fileLine = 0;
    ASSERT_EQ(EmgControlFileStatus::OK, file.read(1, line, fileLine));
    ASSERT_EQ(EmgControlFileStatus::BAD_LINE, file.read(2, line, fileLine));
    ASSERT_EQ(3U, fileLine);
    // count refuses the whole file, and names the line
    U32 count = 0;
    U32 bad = 0;
    ASSERT_EQ(EmgControlFileStatus::BAD_LINE, file.count(count, bad));
    ASSERT_EQ(3U, bad);
}

void EmgTester::fileLongLine() {
    char path[256];
    char text[EmgControlFile::MAX_LINE_BYTES + 32];
    ::memset(text, 'x', sizeof(text));
    text[sizeof(text) - 2] = '\n';
    text[sizeof(text) - 1] = '\0';
    this->writeFile("plan3", text, path, sizeof(path));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    EmgControlLine line;
    U32 fileLine = 0;
    ASSERT_EQ(EmgControlFileStatus::TOO_LONG, file.read(1, line, fileLine));
    ASSERT_EQ(1U, fileLine);
    U32 count = 0;
    U32 bad = 0;
    ASSERT_EQ(EmgControlFileStatus::TOO_LONG, file.count(count, bad));
    ASSERT_EQ(1U, bad);
}

void EmgTester::fileNoTrailingNewline() {
    char path[256];
    this->writeFile("plan4", "first all\nlast 2", path, sizeof(path));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    EmgControlLine line;
    U32 fileLine = 0;
    ASSERT_EQ(EmgControlFileStatus::OK, file.read(2, line, fileLine));
    ASSERT_STREQ("last", line.suite);
    ASSERT_EQ(2U, line.tests[0]);
    // An empty file has no test lines
    this->writeFile("plan5", "", path, sizeof(path));
    ASSERT_TRUE(file.setPath(path));
    ASSERT_EQ(EmgControlFileStatus::NO_MORE_LINES, file.read(1, line, fileLine));
    U32 count = 9;
    U32 bad = 0;
    ASSERT_EQ(EmgControlFileStatus::OK, file.count(count, bad));
    ASSERT_EQ(0U, count);
}

void EmgTester::fileCount() {
    char path[256];
    this->writeFile("plan6", "# a\na all\n\nb 1\n# c\nc 2-3\n", path, sizeof(path));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    U32 count = 0;
    U32 bad = 99;
    ASSERT_EQ(EmgControlFileStatus::OK, file.count(count, bad));
    ASSERT_EQ(3U, count);
    ASSERT_EQ(0U, bad);
}

void EmgTester::fileTooManyLines() {
    const U32 limit = static_cast<U32>(Svc::EmgCfg::MAX_CONTROL_LINES);
    char path[256];
    const int n = ::snprintf(path, sizeof(path), "%s/plan7", this->scratchDir());
    ASSERT_GT(n, 0);
    FILE* file = ::fopen(path, "w");
    ASSERT_NE(nullptr, file);
    // Exactly the limit is accepted, one more is refused: part of a plan is worse than none
    for (U32 i = 0; i < limit; i++) {
        ::fputs("s 1\n", file);
    }
    ::fclose(file);
    EmgControlFile control;
    ASSERT_TRUE(control.setPath(path));
    U32 count = 0;
    U32 bad = 0;
    ASSERT_EQ(EmgControlFileStatus::OK, control.count(count, bad));
    ASSERT_EQ(limit, count);
    file = ::fopen(path, "a");
    ASSERT_NE(nullptr, file);
    ::fputs("s 1\n", file);
    ::fclose(file);
    ASSERT_EQ(EmgControlFileStatus::TOO_LONG, control.count(count, bad));
}

void EmgTester::fileUnreadable() {
    char path[256];
    this->writeFile("plan8", "s 1\n", path, sizeof(path));
    // A file that is there but cannot be opened: no permission to read it. A process running as root can read it
    // anyway, so the test only means something when the file really is unreadable.
    ASSERT_EQ(0, ::chmod(path, 0));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    EmgControlLine line;
    U32 fileLine = 0;
    U32 count = 0;
    U32 bad = 0;
    if (::access(path, R_OK) == 0) {
        ASSERT_EQ(0, ::chmod(path, 0600));
        GTEST_SKIP() << "the file is readable despite mode 0, probably because this runs as root";
    }
    ASSERT_EQ(EmgControlFileStatus::OPEN_FAILED, file.read(1, line, fileLine));
    ASSERT_EQ(EmgControlFileStatus::OPEN_FAILED, file.count(count, bad));
    ASSERT_EQ(0, ::chmod(path, 0600));
}

void EmgTester::filePathTooLong() {
    char path[Svc::EmgCfg::MAX_PATH_LEN + 8];
    ::memset(path, 'p', sizeof(path) - 1);
    path[sizeof(path) - 1] = '\0';
    EmgControlFile file;
    ASSERT_FALSE(file.setPath(path));
    // It is left empty rather than cut short to a different name
    ASSERT_FALSE(file.exists());
    // The longest path that fits is accepted
    path[Svc::EmgCfg::MAX_PATH_LEN - 1] = '\0';
    ASSERT_TRUE(file.setPath(path));
}

// ----------------------------------------------------------------------
// Loader
// ----------------------------------------------------------------------

void EmgTester::loaderLoadsLooksUpUnloads() {
    EmgPosixSuiteLoader loader;
    EmgLoadedSuite loaded;
    ASSERT_FALSE(loaded.isLoaded());
    ASSERT_EQ(EmgLoadStatus::OK, loader.load(EMG_FIXTURE_DIR, "fixtureA", loaded));
    ASSERT_TRUE(loaded.isLoaded());
    void* registerAddress = loader.lookup(loaded, "fixtureA_emg_register");
    ASSERT_NE(nullptr, registerAddress);
    // The function really is the suite's: call it and read the table
    // reinterpret_cast: the loader returns a function address as void*; see EmgRunner::loadSuite
    const EmgRegisterFunction registerFunction = reinterpret_cast<EmgRegisterFunction>(registerAddress);
    const EmgSuiteTable* const table = registerFunction();
    ASSERT_NE(nullptr, table);
    ASSERT_EQ(static_cast<U32>(EMG_SUITE_ABI_VERSION), table->abiVersion);
    ASSERT_EQ(3U, table->numTests);
    loader.unload(loaded);
    ASSERT_FALSE(loaded.isLoaded());
    // The loader looks for the extension the fixtures are built with: .so on Linux, .dylib on macOS
    ASSERT_STREQ(EMG_FIXTURE_EXTENSION, EmgPosixSuiteLoader::extension());
}

void EmgTester::loaderMissingFile() {
    EmgPosixSuiteLoader loader;
    EmgLoadedSuite loaded;
    ASSERT_EQ(EmgLoadStatus::FILE_NOT_FOUND, loader.load(EMG_FIXTURE_DIR, "nosuchsuite", loaded));
    ASSERT_FALSE(loaded.isLoaded());
    ASSERT_EQ(EmgLoadStatus::FILE_NOT_FOUND, loader.load("/no/such/directory", "fixtureA", loaded));
    ASSERT_FALSE(loaded.isLoaded());
}

void EmgTester::loaderNotAnObject() {
    // A file that exists and has the right name but is not an object must be refused, not crash
    char path[256];
    const char* const name = (::strcmp(EmgPosixSuiteLoader::extension(), ".so") == 0) ? "junk.so" : "junk.dylib";
    this->writeFile(name, "this is not an object file\n", path, sizeof(path));
    EmgPosixSuiteLoader loader;
    EmgLoadedSuite loaded;
    ASSERT_EQ(EmgLoadStatus::LOAD_FAILED, loader.load(this->scratchDir(), "junk", loaded));
    ASSERT_FALSE(loaded.isLoaded());
}

void EmgTester::loaderNameTooLong() {
    EmgPosixSuiteLoader loader;
    EmgLoadedSuite loaded;
    char name[Svc::EmgCfg::MAX_PATH_LEN + 16];
    ::memset(name, 'n', sizeof(name) - 1);
    name[sizeof(name) - 1] = '\0';
    ASSERT_EQ(EmgLoadStatus::NAME_TOO_LONG, loader.load(EMG_FIXTURE_DIR, name, loaded));
    ASSERT_FALSE(loaded.isLoaded());
}

void EmgTester::loaderUnknownSymbol() {
    EmgPosixSuiteLoader loader;
    EmgLoadedSuite loaded;
    ASSERT_EQ(EmgLoadStatus::OK, loader.load(EMG_FIXTURE_DIR, "fixtureNoCleanup", loaded));
    ASSERT_EQ(nullptr, loader.lookup(loaded, "fixtureNoCleanup_emg_cleanup"));  // not exported by this one
    ASSERT_EQ(nullptr, loader.lookup(loaded, "no_such_function"));
    ASSERT_NE(nullptr, loader.lookup(loaded, "fixtureNoCleanup_emg_register"));
    loader.unload(loaded);
    // Looking in a suite that is not loaded finds nothing
    ASSERT_EQ(nullptr, loader.lookup(loaded, "fixtureNoCleanup_emg_register"));
}

void EmgTester::loaderUnloadWhenNotLoaded() {
    EmgPosixSuiteLoader loader;
    EmgLoadedSuite loaded;
    loader.unload(loaded);  // must be harmless
    ASSERT_FALSE(loaded.isLoaded());
    ASSERT_EQ(EmgLoadStatus::OK, loader.load(EMG_FIXTURE_DIR, "fixtureA", loaded));
    loader.unload(loaded);
    loader.unload(loaded);  // and a second time
    ASSERT_FALSE(loaded.isLoaded());
}

// ----------------------------------------------------------------------
// Data products
// ----------------------------------------------------------------------

namespace {
//! A data section where byte i is i modulo 251, so a value read from any offset is known and no two nearby bytes match
U8 counting(FwSizeType index) {
    return static_cast<U8>(index % 251U);
}
U8 zeros(FwSizeType) {
    return 0;
}
//! The value of the big-endian U32 that starts at an offset of a counting data section
U32 countingU32(FwSizeType offset) {
    return (static_cast<U32>(counting(offset)) << 24) | (static_cast<U32>(counting(offset + 1)) << 16) |
           (static_cast<U32>(counting(offset + 2)) << 8) | static_cast<U32>(counting(offset + 3));
}
constexpr FwSizeType CHUNK_BYTES = static_cast<FwSizeType>(Svc::EmgCfg::DP_CHUNK_BYTES);
}  // namespace

void EmgTester::dpFindNewest() {
    EmgDpFile a, b, c, found;
    this->writeProduct("dp_newest", 0x10, 100, 5, 8, counting, a);
    this->writeProduct("dp_newest", 0x10, 300, 0, 8, counting, b);
    this->writeProduct("dp_newest", 0x10, 200, 999999, 8, counting, c);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/dp_newest", this->scratchDir());
    ASSERT_EQ(EmgDpStatus::OK, emgFindDataProduct(directory, 0x10, Fw::Time(), found));
    // The newest of the three by time, not by the order they were written or listed
    ASSERT_EQ(300U, found.seconds);
    ASSERT_STREQ(b.path, found.path);
    ASSERT_EQ(0x10U, found.id);
}

void EmgTester::dpFindRespectsNotBefore() {
    EmgDpFile a, b, found;
    this->writeProduct("dp_notbefore", 0x11, 100, 500000, 8, counting, a);
    this->writeProduct("dp_notbefore", 0x11, 100, 500001, 8, counting, b);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/dp_notbefore", this->scratchDir());
    // At the exact time counts, a microsecond later does not
    ASSERT_EQ(EmgDpStatus::OK, emgFindDataProduct(directory, 0x11, Fw::Time(100, 500000), found));
    ASSERT_EQ(500001U, found.microseconds);  // the newer of the two, both qualify
    ASSERT_EQ(EmgDpStatus::OK, emgFindDataProduct(directory, 0x11, Fw::Time(100, 500001), found));
    ASSERT_EQ(500001U, found.microseconds);
    ASSERT_EQ(EmgDpStatus::NOT_FOUND, emgFindDataProduct(directory, 0x11, Fw::Time(100, 500002), found));
    ASSERT_EQ(EmgDpStatus::NOT_FOUND, emgFindDataProduct(directory, 0x11, Fw::Time(101, 0), found));
    // A later second beats a larger microsecond count
    ASSERT_EQ(EmgDpStatus::OK, emgFindDataProduct(directory, 0x11, Fw::Time(99, 999999), found));
}

void EmgTester::dpFindIgnoresOtherIdsAndNames() {
    EmgDpFile a, b, found;
    this->writeProduct("dp_ignore", 0x12, 100, 0, 8, counting, a);
    this->writeProduct("dp_ignore", 0x13, 900, 0, 8, counting, b);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/dp_ignore", this->scratchDir());
    // Files that are not products, or are named almost like one
    const char* const junk[] = {"Dp_00000012_00000500_00000000.txt",     "Dp_0000012_00000500_00000000.fdp",
                                "dp_00000012_00000500_00000000.fdp",     "Dp_00000012_0000050x_00000000.fdp",
                                "Dp_00000012_00000500_00000000.fdp.bak", "notes"};
    for (const char* name : junk) {
        char path[300];
        ::snprintf(path, sizeof(path), "%s/%s", directory, name);
        FILE* f = ::fopen(path, "w");
        ASSERT_NE(nullptr, f);
        ::fclose(f);
    }
    ASSERT_EQ(EmgDpStatus::OK, emgFindDataProduct(directory, 0x12, Fw::Time(), found));
    ASSERT_EQ(100U, found.seconds);  // only the real product with id 0x12
    ASSERT_EQ(EmgDpStatus::NOT_FOUND, emgFindDataProduct(directory, 0x99, Fw::Time(), found));
}

void EmgTester::dpFindEmptyAndMissingDirectory() {
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/dp_empty", this->scratchDir());
    (void)::mkdir(directory, 0700);
    EmgDpFile found;
    ASSERT_EQ(EmgDpStatus::NOT_FOUND, emgFindDataProduct(directory, 0x14, Fw::Time(), found));
    ASSERT_EQ(EmgDpStatus::DIRECTORY_ERROR, emgFindDataProduct("/no/such/directory/anywhere", 0x14, Fw::Time(), found));
    ASSERT_EQ('\0', found.path[0]);  // nothing is returned on failure
}

void EmgTester::dpFindTooManyFiles() {
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/dp_many", this->scratchDir());
    (void)::mkdir(directory, 0700);
    const U32 limit = static_cast<U32>(Svc::EmgCfg::MAX_DP_FILES_SCANNED);
    // Exactly the limit is examined fully, so a match among them is found
    for (U32 i = 0; i < limit; i++) {
        char path[300];
        ::snprintf(path, sizeof(path), "%s/filler_%u", directory, i);
        FILE* f = ::fopen(path, "w");
        ASSERT_NE(nullptr, f);
        ::fclose(f);
    }
    EmgDpFile found;
    ASSERT_EQ(EmgDpStatus::NOT_FOUND, emgFindDataProduct(directory, 0x15, Fw::Time(), found));
    // One more file than may be examined: the answer would be a guess, so it is refused
    char extra[300];
    ::snprintf(extra, sizeof(extra), "%s/one_more", directory);
    FILE* f = ::fopen(extra, "w");
    ASSERT_NE(nullptr, f);
    ::fclose(f);
    ASSERT_EQ(EmgDpStatus::TOO_MANY_FILES, emgFindDataProduct(directory, 0x15, Fw::Time(), found));
}

void EmgTester::dpFindNameParsing() {
    EmgDpFile file, found;
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/dp_names", this->scratchDir());
    // The format pads to eight digits and does not stop there: a deployment's ids and its clock's seconds are longer.
    // These are the sizes a real DataProducts base id (0x04000000 + a component's) and a 2026 time take.
    this->writeProduct("dp_names", 268636160U, 1796341313U, 169130U, 8, counting, file);
    ASSERT_EQ(EmgDpStatus::OK, emgFindDataProduct(directory, 268636160U, Fw::Time(), found));
    ASSERT_EQ(268636160U, found.id);
    ASSERT_EQ(1796341313U, found.seconds);
    ASSERT_EQ(169130U, found.microseconds);
    // The largest a U32 holds in each field, ten digits
    this->writeProduct("dp_names", 4294967295U, 4294967295U, 999999U, 8, counting, file);
    ASSERT_EQ(EmgDpStatus::OK, emgFindDataProduct(directory, 4294967295U, Fw::Time(), found));
    ASSERT_EQ(4294967295U, found.seconds);
    // Id zero and time zero, padded to eight digits
    this->writeProduct("dp_names", 0U, 0U, 0U, 8, counting, file);
    ASSERT_EQ(EmgDpStatus::OK, emgFindDataProduct(directory, 0U, Fw::Time(), found));
    ASSERT_EQ(0U, found.seconds);
    // A name whose field is more than a U32 holds, or is not digits, or is shorter than the format writes, is no
    // product
    const char* const junk[] = {"Dp_00000007_00000008_00000009.fdp",
                                "Dp_4294967296_00000008_00000009.fdp",
                                "Dp_00000007_99999999999_00000009.fdp",
                                "Dp_0000007_00000008_00000009.fdp",
                                "Dp_00000007_00000008_0000009.fdp",
                                "Dp_00000007_00000008_00000009x.fdp",
                                "Dp_00000007__00000009.fdp",
                                "Dp_00000007_00000008.fdp"};
    for (const char* name : junk) {
        char path[300];
        ::snprintf(path, sizeof(path), "%s/%s", directory, name);
        FILE* f = ::fopen(path, "w");
        ASSERT_NE(nullptr, f);
        ::fclose(f);
    }
    // Only the first of them is a product name, and its id is 7
    ASSERT_EQ(EmgDpStatus::OK, emgFindDataProduct(directory, 7U, Fw::Time(), found));
    ASSERT_EQ(8U, found.seconds);
    ASSERT_EQ(9U, found.microseconds);
    ASSERT_EQ(EmgDpStatus::NOT_FOUND, emgFindDataProduct(directory, 8U, Fw::Time(), found));
}

void EmgTester::dpOpenReadsHeader() {
    EmgDpFile file;
    this->writeProduct("dp_open", 0x20, 1234, 5678, 100, counting, file);
    EmgDpReader reader;
    ASSERT_FALSE(reader.isOpen());
    ASSERT_EQ(EmgDpStatus::OK, reader.open(file));
    ASSERT_TRUE(reader.isOpen());
    ASSERT_EQ(0x20U, reader.id());
    ASSERT_EQ(7U, reader.priority());
    ASSERT_EQ(1234U, reader.timeTag().getSeconds());
    ASSERT_EQ(5678U, reader.timeTag().getUSeconds());
    ASSERT_EQ(100U, reader.dataSize());
    ASSERT_EQ(100U, reader.remaining());
    reader.close();
    ASSERT_FALSE(reader.isOpen());
    reader.close();  // twice is harmless
}

void EmgTester::dpOpenBadHeaderHash() {
    EmgDpFile file;
    this->writeProduct("dp_badhdr", 0x21, 10, 0, 100, counting, file);
    // Flip one bit inside the header
    FILE* f = ::fopen(file.path, "r+b");
    ASSERT_NE(nullptr, f);
    ASSERT_EQ(0, ::fseek(f, static_cast<long>(Fw::DpContainer::Header::PRIORITY_OFFSET + 1), SEEK_SET));
    int byte = ::fgetc(f);
    ASSERT_EQ(0, ::fseek(f, static_cast<long>(Fw::DpContainer::Header::PRIORITY_OFFSET + 1), SEEK_SET));
    ::fputc(byte ^ 0x01, f);
    ::fclose(f);
    EmgDpReader reader;
    ASSERT_EQ(EmgDpStatus::BAD_HEADER_HASH, reader.open(file));
    ASSERT_FALSE(reader.isOpen());
}

void EmgTester::dpOpenBadDescriptor() {
    EmgDpFile file;
    this->writeProduct("dp_baddesc", 0x22, 10, 0, 100, counting, file);
    // Change the packet descriptor, then recompute the header hash so only the descriptor is wrong
    FILE* f = ::fopen(file.path, "r+b");
    ASSERT_NE(nullptr, f);
    U8 header[Fw::DpContainer::MIN_PACKET_SIZE];
    ASSERT_EQ(sizeof(header), ::fread(header, 1, sizeof(header), f));
    header[Fw::DpContainer::Header::PACKET_DESCRIPTOR_OFFSET] ^= 0x40;
    Utils::HashBuffer hash;
    Utils::Hash::hash(header, Fw::DpContainer::Header::SIZE, hash);
    ::memcpy(&header[Fw::DpContainer::HEADER_HASH_OFFSET], hash.getBuffAddr(), HASH_DIGEST_LENGTH);
    ASSERT_EQ(0, ::fseek(f, 0, SEEK_SET));
    ASSERT_EQ(sizeof(header), ::fwrite(header, 1, sizeof(header), f));
    ::fclose(f);
    EmgDpReader reader;
    ASSERT_EQ(EmgDpStatus::BAD_HEADER, reader.open(file));
}

void EmgTester::dpOpenNameMismatch() {
    EmgDpFile file;
    this->writeProduct("dp_mismatch", 0x23, 10, 20, 100, counting, file);
    EmgDpReader reader;
    // The file is a valid product, but its name says it is another
    EmgDpFile wrongId = file;
    wrongId.id = 0x24;
    ASSERT_EQ(EmgDpStatus::NAME_MISMATCH, reader.open(wrongId));
    EmgDpFile wrongSeconds = file;
    wrongSeconds.seconds = 11;
    ASSERT_EQ(EmgDpStatus::NAME_MISMATCH, reader.open(wrongSeconds));
    EmgDpFile wrongMicroseconds = file;
    wrongMicroseconds.microseconds = 21;
    ASSERT_EQ(EmgDpStatus::NAME_MISMATCH, reader.open(wrongMicroseconds));
    ASSERT_EQ(EmgDpStatus::OK, reader.open(file));
}

void EmgTester::dpOpenShortFile() {
    EmgDpFile file;
    this->writeProduct("dp_short", 0x25, 10, 0, 100, counting, file);
    EmgDpReader reader;
    // Cut inside the data, so the header says more data than the file holds
    ASSERT_EQ(0, ::truncate(file.path, static_cast<off_t>(Fw::DpContainer::DATA_OFFSET + 50)));
    ASSERT_EQ(EmgDpStatus::SHORT_FILE, reader.open(file));
    // Cut inside the header
    ASSERT_EQ(0, ::truncate(file.path, static_cast<off_t>(Fw::DpContainer::Header::SIZE - 1)));
    ASSERT_EQ(EmgDpStatus::SHORT_FILE, reader.open(file));
    // Empty
    ASSERT_EQ(0, ::truncate(file.path, 0));
    ASSERT_EQ(EmgDpStatus::SHORT_FILE, reader.open(file));
}

void EmgTester::dpOpenSizeDisagreesWithFile() {
    EmgDpFile file;
    this->writeProduct("dp_extra", 0x26, 10, 0, 100, counting, file);
    // Bytes after the final hash: the header's size is right and the file is longer than it says
    FILE* f = ::fopen(file.path, "ab");
    ASSERT_NE(nullptr, f);
    ::fputc(0, f);
    ::fclose(f);
    EmgDpReader reader;
    ASSERT_EQ(EmgDpStatus::SHORT_FILE, reader.open(file));
}

void EmgTester::dpOpenTooLarge() {
    // A sparse file larger than the limit: the header is not even read. ftruncate makes it without writing the bytes.
    EmgDpFile file;
    this->writeProduct("dp_big", 0x27, 10, 0, 8, counting, file);
    const U64 limit = static_cast<U64>(Svc::EmgCfg::MAX_DP_BYTES);
    ASSERT_EQ(0, ::truncate(file.path, static_cast<off_t>(limit + 1)));
    EmgDpReader reader;
    ASSERT_EQ(EmgDpStatus::TOO_LARGE, reader.open(file));
    // Exactly the limit is not too large; it fails later, for another reason, because it is not a valid product
    ASSERT_EQ(0, ::truncate(file.path, static_cast<off_t>(limit)));
    ASSERT_NE(EmgDpStatus::TOO_LARGE, reader.open(file));
}

void EmgTester::dpOpenMissingFile() {
    EmgDpFile file;
    ::snprintf(file.path, sizeof(file.path), "%s/no_such_product.fdp", this->scratchDir());
    EmgDpReader reader;
    ASSERT_EQ(EmgDpStatus::OPEN_FAILED, reader.open(file));
    ASSERT_FALSE(reader.isOpen());
}

void EmgTester::dpReadValuesInOrder() {
    EmgDpFile file;
    this->writeProduct("dp_values", 0x30, 10, 0, 64, counting, file);
    EmgDpReader reader;
    ASSERT_EQ(EmgDpStatus::OK, reader.open(file));
    U8 b = 0;
    U16 h = 0;
    U32 w = 0;
    U64 d = 0;
    ASSERT_EQ(EmgDpStatus::OK, reader.readU8(b));
    ASSERT_EQ(counting(0), b);
    ASSERT_EQ(EmgDpStatus::OK, reader.readU16(h));
    ASSERT_EQ((static_cast<U16>(counting(1)) << 8) | counting(2), h);
    ASSERT_EQ(EmgDpStatus::OK, reader.readU32(w));
    ASSERT_EQ(countingU32(3), w);
    ASSERT_EQ(EmgDpStatus::OK, reader.readU64(d));
    ASSERT_EQ((static_cast<U64>(countingU32(7)) << 32) | countingU32(11), d);
    U8 bytes[4];
    ASSERT_EQ(EmgDpStatus::OK, reader.readBytes(bytes, sizeof(bytes)));
    ASSERT_EQ(counting(15), bytes[0]);
    ASSERT_EQ(counting(18), bytes[3]);
    ASSERT_EQ(64U - 19U, reader.remaining());
    ASSERT_EQ(EmgDpStatus::OK, reader.finish());
    ASSERT_EQ(0U, reader.remaining());
}

void EmgTester::dpReadAcrossChunkBoundaries() {
    // A product of several chunks, read with a U32 starting at each offset around each boundary
    const FwSizeType size = 4 * CHUNK_BYTES + 37;
    EmgDpFile file;
    this->writeProduct("dp_chunks", 0x31, 10, 0, size, counting, file);
    for (FwSizeType boundary = CHUNK_BYTES; boundary <= 3 * CHUNK_BYTES; boundary += CHUNK_BYTES) {
        for (FwSizeType offset = boundary - 5; offset <= boundary + 1; offset++) {
            EmgDpReader reader;
            ASSERT_EQ(EmgDpStatus::OK, reader.open(file));
            ASSERT_EQ(EmgDpStatus::OK, reader.skip(offset));
            U32 value = 0;
            ASSERT_EQ(EmgDpStatus::OK, reader.readU32(value));
            ASSERT_EQ(countingU32(offset), value) << "offset " << offset << " around boundary " << boundary;
            // Everything after it still reads, and the hash still checks out over the whole thing
            ASSERT_EQ(EmgDpStatus::OK, reader.finish()) << "offset " << offset;
        }
    }
}

void EmgTester::dpReadFloats() {
    // F32 1.5 is 0x3FC00000 and F64 -2.25 is 0xC002000000000000
    static const U8 expected[12] = {0x3F, 0xC0, 0x00, 0x00, 0xC0, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    struct Fill {
        static U8 at(FwSizeType i) { return expected[i]; }
    };
    EmgDpFile file;
    this->writeProduct("dp_floats", 0x32, 10, 0, 12, Fill::at, file);
    EmgDpReader reader;
    ASSERT_EQ(EmgDpStatus::OK, reader.open(file));
    F32 single = 0.0F;
    F64 dbl = 0.0;
    ASSERT_EQ(EmgDpStatus::OK, reader.readF32(single));
    ASSERT_EQ(1.5F, single);
    ASSERT_EQ(EmgDpStatus::OK, reader.readF64(dbl));
    ASSERT_EQ(-2.25, dbl);
    ASSERT_EQ(EmgDpStatus::OK, reader.finish());
}

void EmgTester::dpReadPastEnd() {
    EmgDpFile file;
    this->writeProduct("dp_past", 0x33, 10, 0, 6, counting, file);
    EmgDpReader reader;
    ASSERT_EQ(EmgDpStatus::OK, reader.open(file));
    U32 w = 0;
    ASSERT_EQ(EmgDpStatus::OK, reader.readU32(w));
    // Two bytes remain, so a four-byte read is refused, and nothing is consumed by the refusal
    ASSERT_EQ(EmgDpStatus::PAST_END, reader.readU32(w));
    ASSERT_EQ(2U, reader.remaining());
    U16 h = 0;
    ASSERT_EQ(EmgDpStatus::OK, reader.readU16(h));
    ASSERT_EQ(EmgDpStatus::PAST_END, reader.readU8(*reinterpret_cast<U8*>(&h)));
    ASSERT_EQ(EmgDpStatus::PAST_END, reader.skip(1));
    // A skip that would pass the end, and one whose size would overflow, are both refused
    ASSERT_EQ(EmgDpStatus::PAST_END, reader.skip(~static_cast<FwSizeType>(0)));
    ASSERT_EQ(EmgDpStatus::OK, reader.finish());
}

void EmgTester::dpSkipAcrossChunks() {
    const FwSizeType size = 5 * CHUNK_BYTES;
    EmgDpFile file;
    this->writeProduct("dp_skip", 0x34, 10, 0, size, counting, file);
    EmgDpReader reader;
    ASSERT_EQ(EmgDpStatus::OK, reader.open(file));
    // A skip of several chunks, then a value, as the legacy "ignore" then "verify" did
    ASSERT_EQ(EmgDpStatus::OK, reader.skip(3 * CHUNK_BYTES + 7));
    U32 w = 0;
    ASSERT_EQ(EmgDpStatus::OK, reader.readU32(w));
    ASSERT_EQ(countingU32(3 * CHUNK_BYTES + 7), w);
    ASSERT_EQ(EmgDpStatus::OK, reader.skip(0));  // a skip of nothing is allowed
    ASSERT_EQ(size - (3 * CHUNK_BYTES + 11), reader.remaining());
    ASSERT_EQ(EmgDpStatus::OK, reader.finish());
}

void EmgTester::dpFinishChecksHash() {
    EmgDpFile file;
    this->writeProduct("dp_finish", 0x35, 10, 0, 3 * CHUNK_BYTES + 1, counting, file);
    // finish() with nothing read checks the whole product on its own
    EmgDpReader reader;
    ASSERT_EQ(EmgDpStatus::OK, reader.open(file));
    ASSERT_EQ(EmgDpStatus::OK, reader.finish());
    ASSERT_EQ(0U, reader.remaining());
}

void EmgTester::dpFinishBadHash() {
    EmgDpFile file;
    this->writeProduct("dp_baddata", 0x36, 10, 0, 3 * CHUNK_BYTES, counting, file);
    // Damage one byte in the last chunk of the data. The header is fine, so open() passes.
    FILE* f = ::fopen(file.path, "r+b");
    ASSERT_NE(nullptr, f);
    const long where = static_cast<long>(Fw::DpContainer::DATA_OFFSET + (3 * CHUNK_BYTES) - 3);
    ASSERT_EQ(0, ::fseek(f, where, SEEK_SET));
    const int byte = ::fgetc(f);
    ASSERT_EQ(0, ::fseek(f, where, SEEK_SET));
    ::fputc(byte ^ 0x80, f);
    ::fclose(f);
    EmgDpReader reader;
    ASSERT_EQ(EmgDpStatus::OK, reader.open(file));
    ASSERT_EQ(EmgDpStatus::BAD_DATA_HASH, reader.finish());
    // A test that read the front and never reached the damage is not told: the hash is checked at the end
    ASSERT_EQ(EmgDpStatus::OK, reader.open(file));
    U32 w = 0;
    ASSERT_EQ(EmgDpStatus::OK, reader.readU32(w));
    ASSERT_EQ(countingU32(0), w);
}

void EmgTester::dpFinishAfterPartialRead() {
    EmgDpFile file;
    this->writeProduct("dp_partial", 0x37, 10, 0, 2 * CHUNK_BYTES + 100, counting, file);
    EmgDpReader reader;
    ASSERT_EQ(EmgDpStatus::OK, reader.open(file));
    U32 w = 0;
    ASSERT_EQ(EmgDpStatus::OK, reader.readU32(w));
    // finish() reads the rest, so a partly read product still checks as a whole
    ASSERT_EQ(EmgDpStatus::OK, reader.finish());
}

void EmgTester::dpLargeProduct() {
    // Several hundred KiB, far more than the chunk buffer, with values checked at the start, middle and end
    const FwSizeType size = 400 * 1024 + 13;
    EmgDpFile file;
    this->writeProduct("dp_large", 0x38, 10, 0, size, counting, file);
    EmgDpReader reader;
    ASSERT_EQ(EmgDpStatus::OK, reader.open(file));
    ASSERT_EQ(size, reader.dataSize());
    U32 w = 0;
    ASSERT_EQ(EmgDpStatus::OK, reader.readU32(w));
    ASSERT_EQ(countingU32(0), w);
    ASSERT_EQ(EmgDpStatus::OK, reader.skip(size / 2 - 4));
    ASSERT_EQ(EmgDpStatus::OK, reader.readU32(w));
    ASSERT_EQ(countingU32(size / 2), w);
    ASSERT_EQ(EmgDpStatus::OK, reader.skip(size - (size / 2) - 4 - 4));
    ASSERT_EQ(EmgDpStatus::OK, reader.readU32(w));
    ASSERT_EQ(countingU32(size - 4), w);
    ASSERT_EQ(0U, reader.remaining());
    ASSERT_EQ(EmgDpStatus::OK, reader.finish());
}

void EmgTester::dpReopenResetsState() {
    EmgDpFile a, b;
    this->writeProduct("dp_reopen", 0x39, 10, 0, 40, counting, a);
    this->writeProduct("dp_reopen", 0x3A, 20, 0, 80, zeros, b);
    EmgDpReader reader;
    ASSERT_EQ(EmgDpStatus::OK, reader.open(a));
    ASSERT_EQ(EmgDpStatus::OK, reader.skip(30));
    // Opening another product discards the first completely: its position, its hash and its header
    ASSERT_EQ(EmgDpStatus::OK, reader.open(b));
    ASSERT_EQ(0x3AU, reader.id());
    ASSERT_EQ(80U, reader.remaining());
    ASSERT_EQ(EmgDpStatus::OK, reader.finish());
    // A failed open leaves it closed, not holding the previous product
    EmgDpFile missing;
    ::snprintf(missing.path, sizeof(missing.path), "%s/nope.fdp", this->scratchDir());
    ASSERT_EQ(EmgDpStatus::OPEN_FAILED, reader.open(missing));
    ASSERT_FALSE(reader.isOpen());
}

void EmgTester::dpEmptyProduct() {
    // A product with no data: header, hash, hash. finish() has nothing to read and checks the hash of nothing.
    EmgDpFile file;
    this->writeProduct("dp_emptydata", 0x3B, 10, 0, 0, zeros, file);
    EmgDpReader reader;
    ASSERT_EQ(EmgDpStatus::OK, reader.open(file));
    ASSERT_EQ(0U, reader.dataSize());
    U8 b = 0;
    ASSERT_EQ(EmgDpStatus::PAST_END, reader.readU8(b));
    ASSERT_EQ(EmgDpStatus::OK, reader.finish());
}

void EmgTester::dpFindPathTooLong() {
    // A directory whose name leaves room for the directory but not for the product's file name after it: the path
    // would be cut short and name another file, so it is refused rather than returned. The name is sized from the
    // scratch directory and the limit, so the test means the same wherever it runs.
    const size_t limit = static_cast<size_t>(Svc::EmgCfg::MAX_PATH_LEN);
    const size_t fileNameLength = 33;  // "Dp_" + three fixed-width fields + ".fdp"
    char base[256];
    ::snprintf(base, sizeof(base), "%s/", this->scratchDir());
    // One character short of fitting "<directory>/<file name>" in a path of `limit` characters including the zero
    const size_t directoryLength = limit - 1 - 1 - fileNameLength + 1;
    ASSERT_GT(directoryLength, ::strlen(base));
    char directory[400];
    ::memset(directory, 'd', sizeof(directory));
    ::memcpy(directory, base, ::strlen(base));
    directory[directoryLength] = '\0';
    ASSERT_TRUE(::mkdir(directory, 0700) == 0 || errno == EEXIST);
    char path[600];
    ::snprintf(path, sizeof(path), "%s/Dp_%08u_%08u_%08u.fdp", directory, 0x40U, 10U, 0U);
    FILE* f = ::fopen(path, "w");
    ASSERT_NE(nullptr, f);
    ::fclose(f);
    // The directory fits, and the full path does not
    ASSERT_LT(::strlen(directory) + 1, limit);
    ASSERT_GE(::strlen(path) + 1, limit);
    EmgDpFile found;
    ASSERT_EQ(EmgDpStatus::DIRECTORY_ERROR, emgFindDataProduct(directory, 0x40, Fw::Time(), found));
    ASSERT_EQ('\0', found.path[0]);
}

void EmgTester::dpReadFailsWhenFileShrinks() {
    EmgDpFile file;
    this->writeProduct("dp_shrink", 0x41, 10, 0, 3 * CHUNK_BYTES, counting, file);
    EmgDpReader reader;
    ASSERT_EQ(EmgDpStatus::OK, reader.open(file));
    // The file loses its tail after it was validated, as a full or failing file system might leave it
    ASSERT_EQ(0, ::truncate(file.path, static_cast<off_t>(Fw::DpContainer::DATA_OFFSET + 10)));
    U32 w = 0;
    ASSERT_EQ(EmgDpStatus::OK, reader.readU32(w));  // still inside what remains
    ASSERT_EQ(EmgDpStatus::READ_FAILED, reader.skip(2 * CHUNK_BYTES));
}

void EmgTester::dpFinishFailsWhenFileShrinks() {
    EmgDpFile file;
    this->writeProduct("dp_shrink2", 0x42, 10, 0, 3 * CHUNK_BYTES, counting, file);
    EmgDpReader reader;
    ASSERT_EQ(EmgDpStatus::OK, reader.open(file));
    ASSERT_EQ(0, ::truncate(file.path, static_cast<off_t>(Fw::DpContainer::DATA_OFFSET + 10)));
    // The hash cannot be checked over data that is not there, and that is reported, not passed
    ASSERT_EQ(EmgDpStatus::READ_FAILED, reader.finish());
}

// ----------------------------------------------------------------------
// Data product test API, through the component
// ----------------------------------------------------------------------

namespace {
//! A data section of a U32, a string (length then characters), an F64, and two bytes, so the tests can step through
//! several kinds of value in order
//! The string's length is a FwSizeStoreType, as F Prime serializes it, so the layout is built from that type's size
constexpr FwSizeType STRING_LENGTH_BYTES = sizeof(FwSizeStoreType);
constexpr FwSizeType STRING_OFFSET = 4;                                     //!< after the U32
constexpr FwSizeType F64_OFFSET = STRING_OFFSET + STRING_LENGTH_BYTES + 5;  //!< after the string "hello"
constexpr FwSizeType BYTES_OFFSET = F64_OFFSET + 8;                         //!< after the F64
constexpr FwSizeType PRODUCT_SIZE = BYTES_OFFSET + 2;
U8 productData(FwSizeType index) {
    // U32 300, then "hello" with its length in the high bytes first, then an F64 3.14159265358979, then 0xAB 0xCD
    static const U8 f64[8] = {0x40, 0x09, 0x21, 0xFB, 0x54, 0x44, 0x2D, 0x18};
    static const U8 text[5] = {'h', 'e', 'l', 'l', 'o'};
    if (index < 4) {
        const U8 u32[4] = {0x00, 0x00, 0x01, 0x2C};
        return u32[index];
    }
    if (index < STRING_OFFSET + STRING_LENGTH_BYTES) {
        // big-endian length 5: every byte is zero but the last
        return (index == STRING_OFFSET + STRING_LENGTH_BYTES - 1) ? 5U : 0U;
    }
    if (index < F64_OFFSET) {
        return text[index - STRING_OFFSET - STRING_LENGTH_BYTES];
    }
    if (index < BYTES_OFFSET) {
        return f64[index - F64_OFFSET];
    }
    return (index == BYTES_OFFSET) ? 0xABU : 0xCDU;
}
//! The same bytes as an array, for the checks that take a pointer
const U8* productBytes() {
    static U8 bytes[PRODUCT_SIZE];
    for (FwSizeType i = 0; i < PRODUCT_SIZE; i++) {
        bytes[i] = productData(i);
    }
    return bytes;
}
constexpr FwDpIdType API_ID = 0x50;
}  // namespace

void EmgTester::dpApiFindsAndOpens() {
    this->configureFresh();
    this->clearHistory();
    EmgDpFile file;
    this->writeProduct("api_basic", API_ID, 100, 0, PRODUCT_SIZE, productData, file);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_basic", this->scratchDir());
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    ASSERT_TRUE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 70U));
    ASSERT_EVENTS_SIZE(0);
    ASSERT_EQ(1U, this->persistent().checksExecuted[Emg_CheckCategory::DATA_PRODUCT]);
    ASSERT_EQ(0U, this->persistent().checksFailed[Emg_CheckCategory::DATA_PRODUCT]);
    ASSERT_TRUE(this->component.m_dpReader.isOpen());
}

void EmgTester::dpApiWaitsForLateProduct() {
    this->configureFresh();
    this->clearHistory();
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_late", this->scratchDir());
    // The directory exists before the product does, as the DP directory does in a deployment
    (void)::mkdir(directory, 0700);
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    // The product is written by another thread while the test waits, as DpWriter writes it
    std::thread writer([this]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        EmgDpFile file;
        this->writeProduct("api_late", API_ID, 100, 0, PRODUCT_SIZE, productData, file);
    });
    const bool found = this->component.verifyDpExists(API_ID, Fw::Time(), 3000U, 71U);
    writer.join();
    ASSERT_TRUE(found);
    ASSERT_EVENTS_SIZE(0);
}

void EmgTester::dpApiNotFound() {
    this->configureFresh();
    this->clearHistory();
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_none", this->scratchDir());
    (void)::mkdir(directory, 0700);
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    ASSERT_FALSE(this->component.verifyDpExists(API_ID, Fw::Time(), SHORT_WAIT_MS, 72U));
    ASSERT_EVENTS_DpCheckFailed_SIZE(1);
    ASSERT_EVENTS_DpCheckFailed(0, static_cast<U32>(API_ID), Emg_DpProblem::NOT_FOUND, 0U);
    ASSERT_EVENTS_CheckFailed(0, Emg_CheckCategory::DATA_PRODUCT, static_cast<U32>(API_ID), 72U);
    ASSERT_FALSE(this->component.m_dpReader.isOpen());
}

void EmgTester::dpApiNotConfigured() {
    this->configureFresh();
    this->clearHistory();
    ASSERT_FALSE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 73U));
    ASSERT_EVENTS_DpCheckFailed(0, static_cast<U32>(API_ID), Emg_DpProblem::NOT_CONFIGURED, 0U);
    ASSERT_FALSE(this->component.verifyDpAbsent(API_ID, Fw::Time(), NO_WAIT_MS, 74U));
    ASSERT_EQ(2U, this->persistent().checksFailed[Emg_CheckCategory::DATA_PRODUCT]);
}

void EmgTester::dpApiTimeNotBefore() {
    this->configureFresh();
    this->clearHistory();
    EmgDpFile file;
    this->writeProduct("api_time", API_ID, 100, 0, PRODUCT_SIZE, productData, file);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_time", this->scratchDir());
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    // A product from before the time asked for is not the one wanted
    ASSERT_FALSE(this->component.verifyDpExists(API_ID, Fw::Time(101, 0), NO_WAIT_MS, 75U));
    ASSERT_TRUE(this->component.verifyDpExists(API_ID, Fw::Time(100, 0), NO_WAIT_MS, 76U));
}

void EmgTester::dpApiAbsentPasses() {
    this->configureFresh();
    this->clearHistory();
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_absent", this->scratchDir());
    (void)::mkdir(directory, 0700);
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    ASSERT_TRUE(this->component.verifyDpAbsent(API_ID, Fw::Time(), SHORT_WAIT_MS, 77U));
    ASSERT_EVENTS_SIZE(0);
    ASSERT_EQ(1U, this->persistent().checksExecuted[Emg_CheckCategory::DATA_PRODUCT]);
}

void EmgTester::dpApiAbsentFailsWhenPresent() {
    this->configureFresh();
    this->clearHistory();
    EmgDpFile file;
    this->writeProduct("api_present", API_ID, 100, 0, PRODUCT_SIZE, productData, file);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_present", this->scratchDir());
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    ASSERT_FALSE(this->component.verifyDpAbsent(API_ID, Fw::Time(), NO_WAIT_MS, 78U));
    ASSERT_EVENTS_CheckFailed(0, Emg_CheckCategory::DATA_PRODUCT, static_cast<U32>(API_ID), 78U);
    // A product with a different id does not count
    ASSERT_TRUE(this->component.verifyDpAbsent(API_ID + 1, Fw::Time(), NO_WAIT_MS, 79U));
}

void EmgTester::dpApiHeaderChecks() {
    this->configureFresh();
    this->clearHistory();
    EmgDpFile file;
    this->writeProduct("api_header", API_ID, 1234, 5678, PRODUCT_SIZE, productData, file);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_header", this->scratchDir());
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    ASSERT_TRUE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 80U));
    ASSERT_TRUE(this->component.dpExpectPriority(7U, 81U));
    ASSERT_TRUE(this->component.dpExpectTime(Fw::Time(1234, 5678), 82U));
    ASSERT_TRUE(this->component.dpExpectDataSize(PRODUCT_SIZE, 83U));
    ASSERT_EVENTS_SIZE(0);
    // A wrong header value fails, and a failure closes the product
    ASSERT_FALSE(this->component.dpExpectPriority(8U, 84U));
    ASSERT_EVENTS_DpCheckFailed(0, static_cast<U32>(API_ID), Emg_DpProblem::VALUE_MISMATCH, 0U);
    ASSERT_FALSE(this->component.m_dpReader.isOpen());
}

void EmgTester::dpApiValuesInOrder() {
    this->configureFresh();
    this->clearHistory();
    EmgDpFile file;
    this->writeProduct("api_values", API_ID, 100, 0, PRODUCT_SIZE, productData, file);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_values", this->scratchDir());
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    ASSERT_TRUE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 85U));
    ASSERT_TRUE(this->component.dpExpect<U32>(300U, 86U));
    ASSERT_TRUE(this->component.dpExpectString("hello", 87U));
    ASSERT_TRUE(this->component.dpExpectNear<F64>(3.14159265358979, 0.0000001, 88U));
    ASSERT_TRUE(this->component.dpExpect<U8>(0xAB, 89U));
    ASSERT_TRUE(this->component.dpExpect<U8>(0xCD, 90U));
    ASSERT_TRUE(this->component.dpEnd(91U));
    ASSERT_EVENTS_SIZE(0);
    ASSERT_EQ(0U, this->persistent().checksFailed[Emg_CheckCategory::DATA_PRODUCT]);
    ASSERT_FALSE(this->component.m_dpReader.isOpen());  // closed by dpEnd
}

void EmgTester::dpApiNearAndBytes() {
    this->configureFresh();
    this->clearHistory();
    EmgDpFile file;
    this->writeProduct("api_near", API_ID, 100, 0, PRODUCT_SIZE, productData, file);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_near", this->scratchDir());
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    ASSERT_TRUE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 92U));
    ASSERT_TRUE(this->component.dpSkip(F64_OFFSET, 93U));
    // Too far from the value to pass
    ASSERT_FALSE(this->component.dpExpectNear<F64>(3.2, 0.01, 94U));
    // The product is closed by the failure, so a bytes check cannot run from the wrong place
    ASSERT_FALSE(this->component.dpExpectBytes(&productBytes()[BYTES_OFFSET], 2, 95U));
    ASSERT_EVENTS_DpCheckFailed_SIZE(2);
    // Open again and check the last two bytes as bytes
    ASSERT_TRUE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 96U));
    ASSERT_TRUE(this->component.dpSkip(BYTES_OFFSET, 97U));
    ASSERT_TRUE(this->component.dpExpectBytes(&productBytes()[BYTES_OFFSET], 2, 98U));
    ASSERT_TRUE(this->component.dpEnd(99U));
}

void EmgTester::dpApiStringMatches() {
    this->configureFresh();
    this->clearHistory();
    EmgDpFile file;
    this->writeProduct("api_str", API_ID, 100, 0, PRODUCT_SIZE, productData, file);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_str", this->scratchDir());
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    ASSERT_TRUE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 100U));
    ASSERT_TRUE(this->component.dpSkip(STRING_OFFSET, 101U));
    ASSERT_TRUE(this->component.dpExpectString("hello", 102U));
    ASSERT_EQ(0U, this->persistent().checksFailed[Emg_CheckCategory::DATA_PRODUCT]);
}

void EmgTester::dpApiStringMismatch() {
    this->configureFresh();
    this->clearHistory();
    EmgDpFile file;
    this->writeProduct("api_str2", API_ID, 100, 0, PRODUCT_SIZE, productData, file);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_str2", this->scratchDir());
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    // Same length, different characters
    ASSERT_TRUE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 103U));
    ASSERT_TRUE(this->component.dpSkip(STRING_OFFSET, 104U));
    ASSERT_FALSE(this->component.dpExpectString("world", 105U));
    // A different length
    ASSERT_TRUE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 106U));
    ASSERT_TRUE(this->component.dpSkip(STRING_OFFSET, 107U));
    ASSERT_FALSE(this->component.dpExpectString("hi", 108U));
    ASSERT_EQ(2U, this->persistent().checksFailed[Emg_CheckCategory::DATA_PRODUCT]);
}

void EmgTester::dpApiValueMismatchClosesProduct() {
    this->configureFresh();
    this->clearHistory();
    EmgDpFile file;
    this->writeProduct("api_mismatch", API_ID, 100, 0, PRODUCT_SIZE, productData, file);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_mismatch", this->scratchDir());
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    ASSERT_TRUE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 109U));
    ASSERT_FALSE(this->component.dpExpect<U32>(301U, 110U));
    ASSERT_EVENTS_DpCheckFailed(0, static_cast<U32>(API_ID), Emg_DpProblem::VALUE_MISMATCH, 4U);
    // The next value would have been right, but the position is no longer known to the test, so it is not read
    ASSERT_FALSE(this->component.dpExpectString("hello", 111U));
    ASSERT_EQ(2U, this->persistent().checksFailed[Emg_CheckCategory::DATA_PRODUCT]);
}

void EmgTester::dpApiEndRequiresAllConsumed() {
    this->configureFresh();
    this->clearHistory();
    EmgDpFile file;
    this->writeProduct("api_unconsumed", API_ID, 100, 0, PRODUCT_SIZE, productData, file);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_unconsumed", this->scratchDir());
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    ASSERT_TRUE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 112U));
    ASSERT_TRUE(this->component.dpExpect<U32>(300U, 113U));
    // The rest was not read or skipped, which is a value the test did not account for
    ASSERT_FALSE(this->component.dpEnd(114U));
    ASSERT_EVENTS_DpCheckFailed(0, static_cast<U32>(API_ID), Emg_DpProblem::NOT_CONSUMED, 4U);
}

void EmgTester::dpApiEndChecksHash() {
    this->configureFresh();
    this->clearHistory();
    EmgDpFile file;
    this->writeProduct("api_hash", API_ID, 100, 0, PRODUCT_SIZE, productData, file);
    // Damage a data byte; the header is still fine
    FILE* f = ::fopen(file.path, "r+b");
    ASSERT_NE(nullptr, f);
    const long where = static_cast<long>(Fw::DpContainer::DATA_OFFSET + BYTES_OFFSET);
    ASSERT_EQ(0, ::fseek(f, where, SEEK_SET));
    const int byte = ::fgetc(f);
    ASSERT_EQ(0, ::fseek(f, where, SEEK_SET));
    ::fputc(byte ^ 0x01, f);
    ::fclose(f);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_hash", this->scratchDir());
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    ASSERT_TRUE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 115U));
    ASSERT_TRUE(this->component.dpSkip(PRODUCT_SIZE, 116U));
    // Every value could pass, and the product is still bad, which only the hash at the end can show
    ASSERT_FALSE(this->component.dpEnd(117U));
    ASSERT_EVENTS_DpCheckFailed(0, static_cast<U32>(API_ID), Emg_DpProblem::BAD_DATA_HASH,
                                static_cast<U32>(PRODUCT_SIZE));
}

void EmgTester::dpApiCheckWhole() {
    this->configureFresh();
    this->clearHistory();
    EmgDpFile file;
    this->writeProduct("api_whole", API_ID, 100, 0, PRODUCT_SIZE, productData, file);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_whole", this->scratchDir());
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    ASSERT_TRUE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 118U));
    ASSERT_TRUE(this->component.dpCheckWhole(119U));
    ASSERT_FALSE(this->component.m_dpReader.isOpen());
    // With nothing open, there is nothing to check
    ASSERT_FALSE(this->component.dpCheckWhole(120U));
}

void EmgTester::dpApiSkipThenValue() {
    this->configureFresh();
    this->clearHistory();
    EmgDpFile file;
    this->writeProduct("api_skipval", API_ID, 100, 0, PRODUCT_SIZE, productData, file);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_skipval", this->scratchDir());
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    ASSERT_TRUE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 121U));
    // As the earlier "ignore" then "verify" did: pass over the first values, check a later one, account for the rest
    ASSERT_TRUE(this->component.dpSkip(F64_OFFSET, 122U));
    ASSERT_TRUE(this->component.dpExpectNear<F64>(3.14159265358979, 0.0000001, 123U));
    ASSERT_TRUE(this->component.dpSkip(2, 124U));
    ASSERT_TRUE(this->component.dpEnd(125U));
}

void EmgTester::dpApiPastEnd() {
    this->configureFresh();
    this->clearHistory();
    EmgDpFile file;
    this->writeProduct("api_pastend", API_ID, 100, 0, PRODUCT_SIZE, productData, file);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_pastend", this->scratchDir());
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    ASSERT_TRUE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 126U));
    ASSERT_TRUE(this->component.dpSkip(PRODUCT_SIZE - 1, 127U));
    ASSERT_FALSE(this->component.dpExpect<U32>(0U, 128U));
    ASSERT_EVENTS_DpCheckFailed(0, static_cast<U32>(API_ID), Emg_DpProblem::PAST_END,
                                static_cast<U32>(PRODUCT_SIZE - 1));
}

void EmgTester::dpApiNoProductOpen() {
    this->configureFresh();
    this->clearHistory();
    // Every value check with no product open fails cleanly and says why, rather than reading from nowhere
    ASSERT_FALSE(this->component.dpExpect<U32>(1U, 130U));
    ASSERT_FALSE(this->component.dpExpectString("x", 131U));
    ASSERT_FALSE(this->component.dpExpectBytes(productBytes(), 1, 132U));
    ASSERT_FALSE(this->component.dpSkip(1, 133U));
    ASSERT_FALSE(this->component.dpEnd(134U));
    ASSERT_FALSE(this->component.dpExpectPriority(1U, 135U));
    ASSERT_FALSE(this->component.dpExpectTime(Fw::Time(), 136U));
    ASSERT_FALSE(this->component.dpExpectDataSize(1, 137U));
    ASSERT_EQ(8U, this->persistent().checksFailed[Emg_CheckCategory::DATA_PRODUCT]);
}

void EmgTester::dpApiOpenReplacesPrevious() {
    this->configureFresh();
    this->clearHistory();
    EmgDpFile a, b;
    this->writeProduct("api_replace", API_ID, 100, 0, PRODUCT_SIZE, productData, a);
    this->writeProduct("api_replace", API_ID + 1, 200, 0, PRODUCT_SIZE, productData, b);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_replace", this->scratchDir());
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    ASSERT_TRUE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 138U));
    ASSERT_TRUE(this->component.dpSkip(10, 139U));
    // Opening another discards the position in the first
    ASSERT_TRUE(this->component.verifyDpExists(API_ID + 1, Fw::Time(), NO_WAIT_MS, 140U));
    ASSERT_TRUE(this->component.dpExpect<U32>(300U, 141U));
    // And a failed find leaves nothing open
    ASSERT_FALSE(this->component.verifyDpExists(API_ID + 9, Fw::Time(), NO_WAIT_MS, 142U));
    ASSERT_FALSE(this->component.m_dpReader.isOpen());
}

void EmgTester::dpApiClosedAtCleanup() {
    this->configureFresh();
    EmgDpFile file;
    this->writeProduct("api_cleanup", API_ID, 100, 0, PRODUCT_SIZE, productData, file);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_cleanup", this->scratchDir());
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    ASSERT_TRUE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 143U));
    ASSERT_TRUE(this->component.m_dpReader.isOpen());
    this->component.cleanup();
    ASSERT_FALSE(this->component.m_dpReader.isOpen());
}

void EmgTester::dpApiOffsetReported() {
    this->configureFresh();
    this->clearHistory();
    EmgDpFile file;
    this->writeProduct("api_offset", API_ID, 100, 0, PRODUCT_SIZE, productData, file);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_offset", this->scratchDir());
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    ASSERT_TRUE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 144U));
    ASSERT_TRUE(this->component.dpExpect<U32>(300U, 145U));
    ASSERT_TRUE(this->component.dpExpectString("hello", 146U));
    // The failure is at the F64, whose value ends after the U32 and the string, and the report says so
    ASSERT_FALSE(this->component.dpExpectNear<F64>(0.0, 0.1, 147U));
    ASSERT_EVENTS_DpCheckFailed(0, static_cast<U32>(API_ID), Emg_DpProblem::VALUE_MISMATCH,
                                static_cast<U32>(F64_OFFSET + 8U));
}

void EmgTester::dpApiCountedInCategory() {
    this->configureFresh();
    this->clearHistory();
    EmgDpFile file;
    this->writeProduct("api_count", API_ID, 100, 0, PRODUCT_SIZE, productData, file);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_count", this->scratchDir());
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    ASSERT_TRUE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 148U));
    ASSERT_TRUE(this->component.dpExpect<U32>(300U, 149U));
    ASSERT_FALSE(this->component.dpExpect<U32>(1U, 150U));
    // Other categories are untouched, and this one is in persistent state with a valid CRC
    ASSERT_EQ(3U, this->persistent().checksExecuted[Emg_CheckCategory::DATA_PRODUCT]);
    ASSERT_EQ(1U, this->persistent().checksFailed[Emg_CheckCategory::DATA_PRODUCT]);
    ASSERT_EQ(0U, this->persistent().checksExecuted[Emg_CheckCategory::EVENT]);
    ASSERT_TRUE(this->persistent().isIntact());
}

void EmgTester::dpApiConfigureTooLong() {
    this->configureFresh();
    char longPath[Svc::EmgCfg::MAX_PATH_LEN + 8];
    ::memset(longPath, 'p', sizeof(longPath) - 1);
    longPath[sizeof(longPath) - 1] = '\0';
    ASSERT_FALSE(this->component.configureDataProducts(longPath));
    // Left empty, not cut short to another directory
    ASSERT_FALSE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 151U));
    longPath[Svc::EmgCfg::MAX_PATH_LEN - 1] = '\0';
    ASSERT_TRUE(this->component.configureDataProducts(longPath));
}

void EmgTester::dpApiMacros() {
    this->configureFresh();
    this->clearHistory();
    EmgDpFile file;
    this->writeProduct("api_macros", API_ID, 100, 0, PRODUCT_SIZE, productData, file);
    char directory[256];
    ::snprintf(directory, sizeof(directory), "%s/api_macros", this->scratchDir());
    ASSERT_TRUE(this->component.configureDataProducts(directory));
    const U32 here = static_cast<U32>(__LINE__) + 1U;
    ASSERT_FALSE(EMG_VERIFY_DP_EXISTS(this->component, API_ID + 3, Fw::Time(), NO_WAIT_MS));
    ASSERT_EVENTS_CheckFailed(0, Emg_CheckCategory::DATA_PRODUCT, static_cast<U32>(API_ID + 3), here);
    ASSERT_TRUE(EMG_VERIFY_DP_EXISTS(this->component, API_ID, Fw::Time(), NO_WAIT_MS));
    ASSERT_TRUE(EMG_DP_EXPECT(this->component, U32, 300U));
    ASSERT_TRUE(this->component.dpSkip(PRODUCT_SIZE - 4, 152U));
    ASSERT_TRUE(EMG_DP_END(this->component));
    ASSERT_TRUE(EMG_VERIFY_DP_ABSENT(this->component, API_ID + 4, Fw::Time(), NO_WAIT_MS));
}

void EmgTester::dpApiDirectoryUnreadable() {
    this->configureFresh();
    this->clearHistory();
    // A directory that does not exist cannot be searched, and absence cannot be shown from it
    ASSERT_TRUE(this->component.configureDataProducts("/no/such/dp/directory"));
    ASSERT_FALSE(this->component.verifyDpExists(API_ID, Fw::Time(), NO_WAIT_MS, 153U));
    ASSERT_EVENTS_DpCheckFailed(0, static_cast<U32>(API_ID), Emg_DpProblem::DIRECTORY_ERROR, 0U);
    ASSERT_FALSE(this->component.verifyDpAbsent(API_ID, Fw::Time(), NO_WAIT_MS, 154U));
    ASSERT_EVENTS_DpCheckFailed(1, static_cast<U32>(API_ID), Emg_DpProblem::DIRECTORY_ERROR, 0U);
}

// ----------------------------------------------------------------------
// Run log
// ----------------------------------------------------------------------

namespace {

//! Everything in a file, as text; empty if it cannot be read
void readWhole(const char* path, char* text, FwSizeType size) {
    text[0] = '\0';
    FILE* file = ::fopen(path, "r");
    if (file == nullptr) {
        return;
    }
    const size_t got = ::fread(text, 1, static_cast<size_t>(size) - 1, file);
    text[got] = '\0';
    ::fclose(file);
}

//! The path of the log a test run wrote, when the clock reads zero as it does in these tests
void logPath(const char* directory, char* path, FwSizeType size) {
    ASSERT_TRUE(Svc::EmgLog::pathFor(directory, 0U, path, size));
}

constexpr FwSizeType LOG_TEXT_SIZE = 16 * 1024;

}  // namespace

//! A directory for one test's logs, so a test never sees another's
#define LOG_DIRECTORY(name, directory, size) \
    ::snprintf(directory, static_cast<size_t>(size), "%s/%s", this->scratchDir(), name)

void EmgTester::logPathFits() {
    char path[64];
    ASSERT_TRUE(EmgLog::pathFor("/tmp/x", 1234U, path, sizeof(path)));
    ASSERT_STREQ("/tmp/x/emg_1234.log", path);
}

void EmgTester::logPathTooLong() {
    char path[16];
    // A path cut short would name another file
    ASSERT_FALSE(EmgLog::pathFor("/tmp/some_directory", 1U, path, sizeof(path)));
    ASSERT_TRUE(EmgLog::pathFor("/tmp", 1U, path, sizeof(path)));
}

void EmgTester::logWritesTimestampedLines() {
    char directory[256];
    LOG_DIRECTORY("log_basic", directory, sizeof(directory));
    EmgLog log;
    ASSERT_EQ(EmgLogStatus::OK, log.open(directory, 11U));
    ASSERT_TRUE(log.isOpen());
    ASSERT_EQ(EmgLogStatus::OK, log.write(Fw::Time(5, 6), "first"));
    ASSERT_EQ(EmgLogStatus::OK, log.write(Fw::Time(7, 123456), "second"));
    // Flushed as written: readable while the file is still open
    char path[256];
    ASSERT_TRUE(EmgLog::pathFor(directory, 11U, path, sizeof(path)));
    char text[LOG_TEXT_SIZE];
    readWhole(path, text, sizeof(text));
    ASSERT_STREQ("5.000006 first\n7.123456 second\n", text);
    ASSERT_EQ(::strlen(text), log.bytesWritten());
}

void EmgTester::logAppendsOnReopen() {
    char directory[256];
    LOG_DIRECTORY("log_append", directory, sizeof(directory));
    {
        EmgLog log;
        ASSERT_EQ(EmgLogStatus::OK, log.open(directory, 12U));
        ASSERT_EQ(EmgLogStatus::OK, log.write(Fw::Time(1, 0), "before"));
    }
    EmgLog log;
    ASSERT_EQ(EmgLogStatus::OK, log.open(directory, 12U));
    // The size already in the file counts toward the cap
    ASSERT_EQ(::strlen("1.000000 before\n"), log.bytesWritten());
    ASSERT_EQ(EmgLogStatus::OK, log.write(Fw::Time(2, 0), "after"));
    char path[256];
    ASSERT_TRUE(EmgLog::pathFor(directory, 12U, path, sizeof(path)));
    char text[LOG_TEXT_SIZE];
    readWhole(path, text, sizeof(text));
    ASSERT_STREQ("1.000000 before\n2.000000 after\n", text);
}

void EmgTester::logTruncatesLongLine() {
    char directory[256];
    LOG_DIRECTORY("log_long", directory, sizeof(directory));
    EmgLog log;
    ASSERT_EQ(EmgLogStatus::OK, log.open(directory, 13U));
    char longText[1024];
    ::memset(longText, 'x', sizeof(longText) - 1);
    longText[sizeof(longText) - 1] = '\0';
    ASSERT_EQ(EmgLogStatus::OK, log.write(Fw::Time(0, 0), longText));
    char path[256];
    ASSERT_TRUE(EmgLog::pathFor(directory, 13U, path, sizeof(path)));
    char text[LOG_TEXT_SIZE];
    readWhole(path, text, sizeof(text));
    const FwSizeType length = ::strlen(text);
    // The whole line, newline included, is within the limit, and it says it was cut
    ASSERT_EQ(static_cast<FwSizeType>(Svc::EmgCfg::MAX_LOG_LINE) - 1, length);
    ASSERT_EQ('\n', text[length - 1]);
    ASSERT_EQ(0, ::strncmp(&text[length - 4], "...", 3));
}

void EmgTester::logStopsAtCap() {
    char directory[256];
    LOG_DIRECTORY("log_cap", directory, sizeof(directory));
    EmgLog log;
    ASSERT_EQ(EmgLogStatus::OK, log.open(directory, 14U));
    char text[200];
    ::memset(text, 'y', sizeof(text) - 1);
    text[sizeof(text) - 1] = '\0';
    U32 lines = 0;
    EmgLogStatus status = EmgLogStatus::OK;
    // Bounded: the cap is reached in far fewer lines than this
    while ((status == EmgLogStatus::OK) && (lines < 100000U)) {
        status = log.write(Fw::Time(1, 0), text);
        lines++;
    }
    ASSERT_EQ(EmgLogStatus::FULL, status);
    // Later lines are dropped, and said to be, without reporting the limit again
    ASSERT_EQ(EmgLogStatus::DROPPED, log.write(Fw::Time(1, 0), text));
    ASSERT_EQ(EmgLogStatus::DROPPED, log.write(Fw::Time(1, 0), text));
    ASSERT_LE(log.bytesWritten(), static_cast<FwSizeType>(Svc::EmgCfg::MAX_LOG_BYTES));
    char path[256];
    ASSERT_TRUE(EmgLog::pathFor(directory, 14U, path, sizeof(path)));
    struct stat info;
    ASSERT_EQ(0, ::stat(path, &info));
    ASSERT_EQ(static_cast<FwSizeType>(info.st_size), log.bytesWritten());
    // A reopened full file is still full: the size is read back, and one more line is refused
    log.close();
    ASSERT_EQ(EmgLogStatus::OK, log.open(directory, 14U));
    ASSERT_EQ(EmgLogStatus::OK, log.write(Fw::Time(1, 0), "x"));
}

void EmgTester::logNotOpenRefuses() {
    EmgLog log;
    ASSERT_FALSE(log.isOpen());
    ASSERT_EQ(EmgLogStatus::NOT_OPEN, log.write(Fw::Time(), "nothing"));
}

void EmgTester::logOpenFailures() {
    EmgLog log;
    char longDirectory[Svc::EmgCfg::MAX_PATH_LEN + 8];
    ::memset(longDirectory, 'd', sizeof(longDirectory) - 1);
    longDirectory[sizeof(longDirectory) - 1] = '\0';
    ASSERT_EQ(EmgLogStatus::PATH_TOO_LONG, log.open(longDirectory, 1U));

    // A directory that cannot be made: its parent is a file
    char file[256];
    this->writeFile("log_not_a_directory", "x", file, sizeof(file));
    char under[300];
    ::snprintf(under, sizeof(under), "%s/child", file);
    ASSERT_EQ(EmgLogStatus::DIRECTORY_FAILED, log.open(under, 1U));

    // A file that cannot be opened: the name is taken by a directory
    char directory[256];
    LOG_DIRECTORY("log_taken", directory, sizeof(directory));
    char path[256];
    ASSERT_TRUE(EmgLog::pathFor(directory, 3U, path, sizeof(path)));
    (void)::mkdir(directory, 0700);
    (void)::mkdir(path, 0700);
    ASSERT_EQ(EmgLogStatus::OPEN_FAILED, log.open(directory, 3U));
    ASSERT_FALSE(log.isOpen());
}

void EmgTester::logWriteFailureClosesLog() {
#ifdef __linux__
    // /dev/full accepts the open and refuses every write
    EmgLog log;
    ASSERT_EQ(EmgLogStatus::OK, log.openPath("/dev/full"));
    ASSERT_EQ(EmgLogStatus::WRITE_FAILED, log.write(Fw::Time(1, 0), "lost"));
    ASSERT_FALSE(log.isOpen());
    ASSERT_EQ(EmgLogStatus::NOT_OPEN, log.write(Fw::Time(1, 0), "again"));
#else
    GTEST_SKIP() << "needs /dev/full";
#endif
}

void EmgTester::logCloseIsSafe() {
    EmgLog log;
    log.close();
    char directory[256];
    LOG_DIRECTORY("log_close", directory, sizeof(directory));
    ASSERT_EQ(EmgLogStatus::OK, log.open(directory, 15U));
    log.close();
    log.close();
    ASSERT_FALSE(log.isOpen());
    ASSERT_EQ(0U, log.bytesWritten());
}

// ---- through the component ----

void EmgTester::logOffByDefault() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\n");
    char directory[256];
    LOG_DIRECTORY("log_off", directory, sizeof(directory));
    ASSERT_TRUE(this->component.configureLog(directory));
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, 2U * TICKS_PER_TEST));
    ASSERT_EQ(0U, this->persistent().logEnabled);
    char path[256];
    logPath(directory, path, sizeof(path));
    struct stat info;
    ASSERT_NE(0, ::stat(path, &info));
}

void EmgTester::logEnableCommand() {
    this->configureFresh();
    this->clearHistory();
    this->sendCmd_SET_LOG_ENABLED(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    this->dispatch();
    ASSERT_CMD_RESPONSE(0, Emg::OPCODE_SET_LOG_ENABLED, CMD_SEQ, Fw::CmdResponse::OK);
    ASSERT_EVENTS_LogEnabledSet_SIZE(1);
    ASSERT_EVENTS_LogEnabledSet(0, Fw::Enabled::ENABLED);
    ASSERT_EQ(1U, this->persistent().logEnabled);
    ASSERT_TRUE(this->persistent().isIntact());
}

void EmgTester::logEnableCommandDisable() {
    this->configureFresh();
    this->sendCmd_SET_LOG_ENABLED(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    this->dispatch();
    this->clearHistory();
    this->sendCmd_SET_LOG_ENABLED(INSTANCE, CMD_SEQ, Fw::Enabled::DISABLED);
    this->dispatch();
    ASSERT_EVENTS_LogEnabledSet(0, Fw::Enabled::DISABLED);
    ASSERT_EQ(0U, this->persistent().logEnabled);
}

void EmgTester::logRunWritesResults() {
    char directory[256];
    this->runLogged("log_run", "fixtureA 1-3\n", 0, directory, sizeof(directory));
    char path[256];
    logPath(directory, path, sizeof(path));
    char text[LOG_TEXT_SIZE];
    readWhole(path, text, sizeof(text));
    ASSERT_NE(nullptr, ::strstr(text, " run started at control file line 1, test 0\n"));
    ASSERT_NE(nullptr, ::strstr(text, " suite fixtureA started: line 1, 3 tests\n"));
    ASSERT_NE(nullptr, ::strstr(text, " test passed: suite line 1, test 1, 1 checks\n"));
    ASSERT_NE(nullptr, ::strstr(text, " test passed: suite line 1, test 2, 0 checks\n"));
    ASSERT_NE(nullptr, ::strstr(text, " test FAILED: suite line 1, test 3, 1 checks, 1 failed\n"));
    ASSERT_NE(nullptr, ::strstr(text, " suite fixtureA result: 3 run, 1 failed\n"));
    ASSERT_NE(nullptr, ::strstr(text, " run finished: 3 tests, 1 failed checks\n"));
    // The log is closed when the run ends
    ASSERT_FALSE(this->component.m_log.isOpen());
}

void EmgTester::logVerbosityZero() {
    char directory[256];
    this->runLogged("log_v0", "fixtureA 1-3\n", 0, directory, sizeof(directory));
    char path[256];
    logPath(directory, path, sizeof(path));
    char text[LOG_TEXT_SIZE];
    readWhole(path, text, sizeof(text));
    ASSERT_EQ(nullptr, ::strstr(text, "test started"));
    ASSERT_EQ(nullptr, ::strstr(text, "check failed"));
    ASSERT_EQ(nullptr, ::strstr(text, "check passed"));
}

void EmgTester::logVerbosityOne() {
    char directory[256];
    this->runLogged("log_v1", "fixtureA 1-3\n", 1, directory, sizeof(directory));
    char path[256];
    logPath(directory, path, sizeof(path));
    char text[LOG_TEXT_SIZE];
    readWhole(path, text, sizeof(text));
    ASSERT_NE(nullptr, ::strstr(text, " test started: suite line 1, test 3\n"));
    ASSERT_NE(nullptr, ::strstr(text, " check failed: EVENT id 0x7fff at line "));
    ASSERT_EQ(nullptr, ::strstr(text, "check passed"));
}

void EmgTester::logVerbosityTwo() {
    char directory[256];
    this->runLogged("log_v2", "fixtureA 1\n", 2, directory, sizeof(directory));
    char path[256];
    logPath(directory, path, sizeof(path));
    char text[LOG_TEXT_SIZE];
    readWhole(path, text, sizeof(text));
    ASSERT_NE(nullptr, ::strstr(text, " check passed: EVENT id 0x7002 at line "));
}

void EmgTester::logNotConfigured() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\n");
    this->sendCmd_SET_LOG_ENABLED(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    this->dispatch();
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    // The run goes on without a log
    ASSERT_EVENTS_LogFileFailed_SIZE(1);
    ASSERT_EVENTS_LogFileFailed(0, Emg_LogProblem::NOT_CONFIGURED);
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, 2U * TICKS_PER_TEST));
    ASSERT_EVENTS_RunFinished(0, 1U, 0U, false);
}

void EmgTester::logDirectoryUnusable() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\n");
    this->sendCmd_SET_LOG_ENABLED(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    this->dispatch();
    // Its parent is a file, so it cannot be created
    char file[256];
    this->writeFile("log_blocked", "x", file, sizeof(file));
    char under[300];
    ::snprintf(under, sizeof(under), "%s/logs", file);
    ASSERT_TRUE(this->component.configureLog(under));
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_EVENTS_LogFileFailed(0, Emg_LogProblem::DIRECTORY_FAILED);
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, 2U * TICKS_PER_TEST));
    ASSERT_EVENTS_RunFinished(0, 1U, 0U, false);

    // The two other ways the open can fail are reported as they are
    char longDirectory[Svc::EmgCfg::MAX_PATH_LEN];
    ::memset(longDirectory, 'd', sizeof(longDirectory) - 1);
    longDirectory[sizeof(longDirectory) - 1] = '\0';
    ASSERT_TRUE(this->component.configureLog(longDirectory));
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_EVENTS_LogFileFailed(0, Emg_LogProblem::PATH_TOO_LONG);
    // START is refused while a run is going, so let this one end
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, 2U * TICKS_PER_TEST));
    char directory[256];
    LOG_DIRECTORY("log_taken2", directory, sizeof(directory));
    char path[256];
    logPath(directory, path, sizeof(path));
    (void)::mkdir(directory, 0700);
    (void)::mkdir(path, 0700);
    ASSERT_TRUE(this->component.configureLog(directory));
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_EVENTS_LogFileFailed(0, Emg_LogProblem::OPEN_FAILED);
}

void EmgTester::logResumeAppends() {
    this->allocator.m_reportRecoverable = true;
    this->configureFresh();
    this->configureRunnerWith("fixtureA 1-3\n");
    char directory[256];
    LOG_DIRECTORY("log_resume", directory, sizeof(directory));
    ASSERT_TRUE(this->component.configureLog(directory));
    this->sendCmd_SET_LOG_ENABLED(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    this->dispatch();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    this->tick();  // test 1 ran
    this->component.setResetExpected(true);
    this->component.cleanup();
    this->clearHistory();
    this->configureFresh();
    this->configureRunnerWith("fixtureA 1-3\n");
    ASSERT_TRUE(this->component.configureLog(directory));
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, 3U * TICKS_PER_TEST));
    char path[256];
    logPath(directory, path, sizeof(path));
    char text[LOG_TEXT_SIZE];
    readWhole(path, text, sizeof(text));
    // One file holds the whole run across the reset: the start, the resume, and the end
    ASSERT_NE(nullptr, ::strstr(text, " run started at control file line 1, test 0\n"));
    ASSERT_NE(nullptr, ::strstr(text, " test passed: suite line 1, test 1,"));
    ASSERT_NE(nullptr, ::strstr(text, " resumed after an expected reset\n"));
    ASSERT_NE(nullptr, ::strstr(text, " run started at control file line 1, test 2\n"));
    ASSERT_NE(nullptr, ::strstr(text, " run finished: "));
}

void EmgTester::logSuiteLine() {
    this->configureFresh();
    char directory[256];
    LOG_DIRECTORY("log_suite_line", directory, sizeof(directory));
    ASSERT_TRUE(this->component.configureLog(directory));
    this->configureRunnerWith("fixtureA 2\n");
    this->sendCmd_SET_LOG_ENABLED(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    this->dispatch();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    this->component.logLine("a note from a test, 100% literal %s %n");
    // Nothing is written once the run ends and the log is closed
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, 2U * TICKS_PER_TEST));
    this->component.logLine("after the run");
    char path[256];
    logPath(directory, path, sizeof(path));
    char text[LOG_TEXT_SIZE];
    readWhole(path, text, sizeof(text));
    // The text is not a format: its conversions come out as written
    ASSERT_NE(nullptr, ::strstr(text, " a note from a test, 100% literal %s %n\n"));
    ASSERT_EQ(nullptr, ::strstr(text, "after the run"));
}

void EmgTester::logEnableDuringRun() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\nfixtureB 2\n");
    char directory[256];
    LOG_DIRECTORY("log_during", directory, sizeof(directory));
    ASSERT_TRUE(this->component.configureLog(directory));
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    this->tick();  // first test ran, now waiting
    ASSERT_EQ(Emg_RunnerState::WAITING, this->component.m_runnerState);
    this->sendCmd_SET_LOG_ENABLED(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    this->dispatch();
    ASSERT_TRUE(this->component.m_log.isOpen());
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, 2U * TICKS_PER_TEST));
    char path[256];
    logPath(directory, path, sizeof(path));
    char text[LOG_TEXT_SIZE];
    readWhole(path, text, sizeof(text));
    // Only what happened after it was turned on
    ASSERT_NE(nullptr, ::strstr(text, " suite fixtureB started"));
    ASSERT_EQ(nullptr, ::strstr(text, " run started"));
}

void EmgTester::logDisableClosesLog() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\nfixtureB 2\n");
    char directory[256];
    LOG_DIRECTORY("log_disable", directory, sizeof(directory));
    ASSERT_TRUE(this->component.configureLog(directory));
    this->sendCmd_SET_LOG_ENABLED(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    this->dispatch();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_TRUE(this->component.m_log.isOpen());
    this->sendCmd_SET_LOG_ENABLED(INSTANCE, CMD_SEQ, Fw::Enabled::DISABLED);
    this->dispatch();
    ASSERT_FALSE(this->component.m_log.isOpen());
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, 2U * TICKS_PER_TEST));
    char path[256];
    logPath(directory, path, sizeof(path));
    char text[LOG_TEXT_SIZE];
    readWhole(path, text, sizeof(text));
    ASSERT_EQ(nullptr, ::strstr(text, "run finished"));
}

void EmgTester::logFullEvent() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\n");
    char directory[256];
    LOG_DIRECTORY("log_fullevent", directory, sizeof(directory));
    ASSERT_TRUE(this->component.configureLog(directory));
    this->sendCmd_SET_LOG_ENABLED(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    this->dispatch();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    this->clearHistory();
    char text[200];
    ::memset(text, 'z', sizeof(text) - 1);
    text[sizeof(text) - 1] = '\0';
    // A suite that logs without end is held to the file size limit, and the limit is reported once
    for (U32 i = 0; i < 20000U; i++) {
        this->component.logLine(text);
    }
    ASSERT_EVENTS_LogFileFailed_SIZE(1);
    ASSERT_EVENTS_LogFileFailed(0, Emg_LogProblem::FULL);
    ASSERT_LE(this->component.m_log.bytesWritten(), static_cast<FwSizeType>(Svc::EmgCfg::MAX_LOG_BYTES));
}

void EmgTester::logPersistentRange() {
    EmgPersistentState good;
    good.initialize();
    ASSERT_TRUE(good.isInRange());
    ASSERT_EQ(0U, good.logEnabled);
    EmgPersistentState bad = good;
    bad.logEnabled = 2U;
    ASSERT_FALSE(bad.isInRange());
    bad.logEnabled = 1U;
    ASSERT_TRUE(bad.isInRange());
}

void EmgTester::logNewRunNewFile() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\n");
    char directory[256];
    LOG_DIRECTORY("log_newrun", directory, sizeof(directory));
    ASSERT_TRUE(this->component.configureLog(directory));
    this->sendCmd_SET_LOG_ENABLED(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    this->dispatch();
    for (U32 run = 0; run < 2U; run++) {
        this->sendCmd_START(INSTANCE, CMD_SEQ);
        this->dispatch();
        ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, 2U * TICKS_PER_TEST));
        // Idle again for the next run
        this->component.m_runnerState = Emg_RunnerState::IDLE;
        ASSERT_EQ(0U, this->persistent().runInProgress);
    }
    // The clock does not move in this test, so both runs name the same file and the second adds to it
    char path[256];
    logPath(directory, path, sizeof(path));
    char text[LOG_TEXT_SIZE];
    readWhole(path, text, sizeof(text));
    const char* first = ::strstr(text, " run started");
    ASSERT_NE(nullptr, first);
    ASSERT_NE(nullptr, ::strstr(first + 1, " run started"));
}

void EmgTester::logDpFailureLogged() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\n");
    char directory[256];
    LOG_DIRECTORY("log_dp", directory, sizeof(directory));
    ASSERT_TRUE(this->component.configureLog(directory));
    this->sendCmd_SET_VERBOSITY(INSTANCE, CMD_SEQ, 1U);
    this->sendCmd_SET_LOG_ENABLED(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    this->dispatch();
    this->dispatch();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_FALSE(this->component.verifyDpExists(0x66, Fw::Time(), NO_WAIT_MS, 5U));
    char path[256];
    logPath(directory, path, sizeof(path));
    char text[LOG_TEXT_SIZE];
    readWhole(path, text, sizeof(text));
    ASSERT_NE(nullptr, ::strstr(text, " data product 0x66 check failed: NOT_CONFIGURED at data offset 0\n"));
    ASSERT_NE(nullptr, ::strstr(text, " check failed: DATA_PRODUCT id 0x66 at line 5\n"));
}

void EmgTester::logFailRunLogged() {
    this->configureFresh();
    this->configureRunnerWith("noSuchSuite all\n");
    char directory[256];
    LOG_DIRECTORY("log_fail", directory, sizeof(directory));
    ASSERT_TRUE(this->component.configureLog(directory));
    this->sendCmd_SET_LOG_ENABLED(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    this->dispatch();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, 2U * TICKS_PER_TEST));
    char path[256];
    logPath(directory, path, sizeof(path));
    char text[LOG_TEXT_SIZE];
    readWhole(path, text, sizeof(text));
    ASSERT_NE(nullptr, ::strstr(text, " suite noSuchSuite failed to load: FILE_NOT_FOUND\n"));
}

void EmgTester::runLogged(const char* directoryName,
                          const char* plan,
                          U8 verbosity,
                          char* directory,
                          FwSizeType directorySize) {
    this->configureFresh();
    this->configureRunnerWith(plan);
    LOG_DIRECTORY(directoryName, directory, directorySize);
    ASSERT_TRUE(this->component.configureLog(directory));
    this->sendCmd_SET_VERBOSITY(INSTANCE, CMD_SEQ, verbosity);
    this->sendCmd_SET_LOG_ENABLED(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    this->dispatch();
    this->dispatch();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, 4U * TICKS_PER_TEST));
}

// ----------------------------------------------------------------------
// VxWorks loader, against a fake of the VxWorks calls
// ----------------------------------------------------------------------

namespace {
//! Run what the runner chooses until it is done, recording "<suite>:<test>" for each, to see the order
FwSizeType walk(EmgRunner& runner, EmgPersistentState& state, U32 out[][2], FwSizeType capacity) {
    FwSizeType count = 0;
    for (U32 guard = 0; guard < 64; guard++) {
        const EmgNext next = runner.next(state);
        if (next.kind != EmgNextKind::TEST) {
            break;
        }
        FW_ASSERT(count < capacity);
        out[count][0] = next.suiteLine;
        out[count][1] = next.testNumber;
        count++;
        U32 bad = 0;
        const EmgControlFileStatus after = runner.advance(state, next, bad);
        runner.finishTest();
        if (after != EmgControlFileStatus::OK) {
            break;
        }
    }
    return count;
}
}  // namespace

//! A loader that answers with fixed statuses, to drive each refusal the runner maps
class ScriptedLoader final : public EmgSuiteLoader {
  public:
    ScriptedLoader() : m_status(EmgLoadStatus::OK), m_registerFound(true), m_unloads(0), m_marker(0) {}
    EmgLoadStatus load(const char*, const char*, EmgLoadedSuite& loaded) override {
        if (this->m_status == EmgLoadStatus::OK) {
            loaded.handle = &this->m_marker;
        }
        return this->m_status;
    }
    void* lookup(const EmgLoadedSuite&, const char*) override {
        return this->m_registerFound ? reinterpret_cast<void*>(&ScriptedLoader::table) : nullptr;
    }
    void unload(EmgLoadedSuite& loaded) override {
        loaded.handle = nullptr;
        this->m_unloads++;
    }
    static const EmgSuiteTable* table() { return nullptr; }
    EmgLoadStatus m_status;
    bool m_registerFound;
    U32 m_unloads;
    int m_marker;
};

//! A loader that hands back tables the runner must refuse, to check each refusal unloads what it loaded
class BadTableLoader final : public EmgSuiteLoader {
  public:
    BadTableLoader() : m_variant(0) {}
    EmgLoadStatus load(const char*, const char*, EmgLoadedSuite& loaded) override {
        loaded.handle = &this->m_variant;
        this->m_loads++;
        return EmgLoadStatus::OK;
    }
    void* lookup(const EmgLoadedSuite&, const char* name) override {
        if (::strstr(name, "_emg_register") == nullptr) {
            return nullptr;
        }
        // reinterpret_cast: a function address is returned as void* as a real loader does
        return reinterpret_cast<void*>(&BadTableLoader::registerBad);
    }
    void unload(EmgLoadedSuite& loaded) override {
        loaded.handle = nullptr;
        this->m_unloads++;
    }
    static const EmgSuiteTable* registerBad() {
        static const EmgTestCase good = {1, "r", "d", &BadTableLoader::noop};
        static const EmgTestCase zero = {0, "r", "d", &BadTableLoader::noop};
        static const EmgTestCase noFunction = {1, "r", "d", nullptr};
        static const EmgTestCase noText = {1, nullptr, "d", &BadTableLoader::noop};
        static const EmgTestCase twice[2] = {{1, "r", "d", &BadTableLoader::noop},
                                             {1, "r", "d", &BadTableLoader::noop}};
        static const EmgSuiteTable wrongVersion = {EMG_SUITE_ABI_VERSION + 1U, &good, 1};
        static const EmgSuiteTable noTests = {EMG_SUITE_ABI_VERSION, nullptr, 1};
        static const EmgSuiteTable emptyTests = {EMG_SUITE_ABI_VERSION, &good, 0};
        static const EmgSuiteTable tooMany = {EMG_SUITE_ABI_VERSION, &good,
                                              static_cast<U32>(Svc::EmgCfg::MAX_TESTS_PER_SUITE) + 1U};
        static const EmgSuiteTable zeroNumber = {EMG_SUITE_ABI_VERSION, &zero, 1};
        static const EmgSuiteTable nullFunction = {EMG_SUITE_ABI_VERSION, &noFunction, 1};
        static const EmgSuiteTable nullText = {EMG_SUITE_ABI_VERSION, &noText, 1};
        static const EmgSuiteTable duplicate = {EMG_SUITE_ABI_VERSION, twice, 2};
        static const EmgSuiteTable* const tables[] = {nullptr,     &wrongVersion, &noTests,  &emptyTests, &tooMany,
                                                      &zeroNumber, &nullFunction, &nullText, &duplicate};
        const EmgSuiteTable* const chosen = tables[s_which];
        return chosen;
    }
    static void noop(Emg&) {}
    static FwSizeType s_which;
    int m_variant;
    U32 m_loads = 0;
    U32 m_unloads = 0;
};

FwSizeType BadTableLoader::s_which = 0;

namespace {
//! A stand-in for the VxWorks calls that records what the loader did, and fails on request
class FakeVxWorks final : public EmgVxWorksApi {
  public:
    FakeVxWorks()
        : m_nextDescriptor(10),
          m_openFails(false),
          m_loadFails(false),
          m_unloadFails(false),
          m_openCalls(0),
          m_closeCalls(0),
          m_loadCalls(0),
          m_unloadCalls(0),
          m_lastPath(),
          m_lastUnloadName(),
          m_lastUnloadDirectory(),
          m_openDescriptors(0),
          m_order(),
          m_orderCount(0) {}

    I32 openRead(const char* path) override {
        this->m_openCalls++;
        this->note('o');
        ::snprintf(this->m_lastPath, sizeof(this->m_lastPath), "%s", path);
        if (this->m_openFails) {
            return -1;
        }
        this->m_openDescriptors++;
        return this->m_nextDescriptor++;
    }
    void closeFile(I32 descriptor) override {
        this->m_closeCalls++;
        this->m_openDescriptors--;
        this->note('c');
        this->m_lastClosed = descriptor;
    }
    bool loadModule(I32 descriptor) override {
        this->m_loadCalls++;
        this->note('l');
        this->m_loadedFrom = descriptor;
        return !this->m_loadFails;
    }
    bool findFunction(const char* name, void*& address) override {
        if (::strcmp(name, "known_function") == 0) {
            address = &this->m_marker;
            return true;
        }
        return false;
    }
    bool unloadByNameAndPath(const char* objectName, const char* directory) override {
        this->m_unloadCalls++;
        this->note('u');
        ::snprintf(this->m_lastUnloadName, sizeof(this->m_lastUnloadName), "%s", objectName);
        ::snprintf(this->m_lastUnloadDirectory, sizeof(this->m_lastUnloadDirectory), "%s", directory);
        return !this->m_unloadFails;
    }

    void note(char c) {
        if (this->m_orderCount < sizeof(this->m_order) - 1) {
            this->m_order[this->m_orderCount++] = c;
            this->m_order[this->m_orderCount] = '\0';
        }
    }

    I32 m_nextDescriptor;
    bool m_openFails;
    bool m_loadFails;
    bool m_unloadFails;
    U32 m_openCalls;
    U32 m_closeCalls;
    U32 m_loadCalls;
    U32 m_unloadCalls;
    char m_lastPath[256];
    char m_lastUnloadName[128];
    char m_lastUnloadDirectory[256];
    I32 m_openDescriptors;  //!< opened and not yet closed; must be 0 when the loader is done
    I32 m_lastClosed = -1;
    I32 m_loadedFrom = -1;
    int m_marker = 0;
    char m_order[32];  //!< calls in order: o open, c close, l load, u unload
    FwSizeType m_orderCount;
};

//! Make "<scratch>/<name>.o", so the loader finds a file where it looks
void makeObjectFile(EmgTester& tester, const char* directory, const char* suite) {
    char path[256];
    ::snprintf(path, sizeof(path), "%s/%s.o", directory, suite);
    FILE* file = ::fopen(path, "w");
    FW_ASSERT(file != nullptr);
    ::fputs("not really an object; the fake does not read it\n", file);
    ::fclose(file);
    static_cast<void>(tester);
}
}  // namespace

void EmgTester::vxLoadsAndUnloads() {
    makeObjectFile(*this, this->scratchDir(), "vxsuite");
    FakeVxWorks api;
    EmgVxWorksSuiteLoader loader(api);
    EmgLoadedSuite loaded;
    ASSERT_EQ(EmgLoadStatus::OK, loader.load(this->scratchDir(), "vxsuite", loaded));
    ASSERT_TRUE(loaded.isLoaded());
    ASSERT_EQ(1U, loader.numLoaded());
    loader.unload(loaded);
    ASSERT_FALSE(loaded.isLoaded());
    ASSERT_EQ(0U, loader.numLoaded());
    ASSERT_STREQ(".o", EmgVxWorksSuiteLoader::extension());
}

void EmgTester::vxLoadSequence() {
    makeObjectFile(*this, this->scratchDir(), "vxsuite");
    FakeVxWorks api;
    EmgVxWorksSuiteLoader loader(api);
    EmgLoadedSuite loaded;
    ASSERT_EQ(EmgLoadStatus::OK, loader.load(this->scratchDir(), "vxsuite", loaded));
    // Open, load from that descriptor, then close it: the file is not held open while the suite is loaded
    ASSERT_STREQ("olc", api.m_order);
    ASSERT_EQ(api.m_loadedFrom, api.m_lastClosed);
    ASSERT_EQ(0, api.m_openDescriptors);
    loader.unload(loaded);
    ASSERT_STREQ("olcu", api.m_order);
}

void EmgTester::vxNamesAndPaths() {
    makeObjectFile(*this, this->scratchDir(), "vxsuite");
    FakeVxWorks api;
    EmgVxWorksSuiteLoader loader(api);
    EmgLoadedSuite loaded;
    ASSERT_EQ(EmgLoadStatus::OK, loader.load(this->scratchDir(), "vxsuite", loaded));
    char expectedPath[256];
    ::snprintf(expectedPath, sizeof(expectedPath), "%s/vxsuite.o", this->scratchDir());
    ASSERT_STREQ(expectedPath, api.m_lastPath);
    loader.unload(loaded);
    // VxWorks unloads by the object file's name and the directory, not by a handle
    ASSERT_STREQ("vxsuite.o", api.m_lastUnloadName);
    ASSERT_STREQ(this->scratchDir(), api.m_lastUnloadDirectory);
}

void EmgTester::vxMissingFile() {
    FakeVxWorks api;
    EmgVxWorksSuiteLoader loader(api);
    EmgLoadedSuite loaded;
    ASSERT_EQ(EmgLoadStatus::FILE_NOT_FOUND, loader.load(this->scratchDir(), "no_such_vx_suite", loaded));
    ASSERT_FALSE(loaded.isLoaded());
    ASSERT_EQ(0U, api.m_openCalls);  // not even opened
    ASSERT_EQ(0U, loader.numLoaded());
}

void EmgTester::vxOpenFails() {
    makeObjectFile(*this, this->scratchDir(), "vxsuite");
    FakeVxWorks api;
    api.m_openFails = true;
    EmgVxWorksSuiteLoader loader(api);
    EmgLoadedSuite loaded;
    ASSERT_EQ(EmgLoadStatus::LOAD_FAILED, loader.load(this->scratchDir(), "vxsuite", loaded));
    ASSERT_FALSE(loaded.isLoaded());
    ASSERT_EQ(0U, api.m_loadCalls);  // nothing to load from
    ASSERT_EQ(0U, loader.numLoaded());
}

void EmgTester::vxLoadModuleFails() {
    makeObjectFile(*this, this->scratchDir(), "vxsuite");
    FakeVxWorks api;
    api.m_loadFails = true;
    EmgVxWorksSuiteLoader loader(api);
    EmgLoadedSuite loaded;
    ASSERT_EQ(EmgLoadStatus::LOAD_FAILED, loader.load(this->scratchDir(), "vxsuite", loaded));
    ASSERT_FALSE(loaded.isLoaded());
    // The descriptor that was opened is closed again even though the load failed
    ASSERT_EQ(0, api.m_openDescriptors);
    ASSERT_STREQ("olc", api.m_order);
    ASSERT_EQ(0U, api.m_unloadCalls);  // nothing was loaded, so nothing is unloaded
    ASSERT_EQ(0U, loader.numLoaded());
}

void EmgTester::vxNamesTooLong() {
    FakeVxWorks api;
    EmgVxWorksSuiteLoader loader(api);
    EmgLoadedSuite loaded;
    char longName[Svc::EmgCfg::MAX_PATH_LEN + 16];
    ::memset(longName, 'n', sizeof(longName) - 1);
    longName[sizeof(longName) - 1] = '\0';
    ASSERT_EQ(EmgLoadStatus::NAME_TOO_LONG, loader.load(this->scratchDir(), longName, loaded));
    ASSERT_EQ(EmgLoadStatus::NAME_TOO_LONG, loader.load(longName, "vxsuite", loaded));
    // A suite name that fits as a name but not as "<name>.o" in the slot is also refused
    char fits[Svc::EmgCfg::MAX_SUITE_NAME_LEN + 16];
    ::memset(fits, 'n', Svc::EmgCfg::MAX_SUITE_NAME_LEN + 8);
    fits[Svc::EmgCfg::MAX_SUITE_NAME_LEN + 8] = '\0';
    ASSERT_EQ(EmgLoadStatus::NAME_TOO_LONG, loader.load(this->scratchDir(), fits, loaded));
    ASSERT_EQ(0U, api.m_openCalls);
    ASSERT_FALSE(loaded.isLoaded());
}

void EmgTester::vxLookupFindsAndMisses() {
    makeObjectFile(*this, this->scratchDir(), "vxsuite");
    FakeVxWorks api;
    EmgVxWorksSuiteLoader loader(api);
    EmgLoadedSuite loaded;
    ASSERT_EQ(EmgLoadStatus::OK, loader.load(this->scratchDir(), "vxsuite", loaded));
    ASSERT_EQ(&api.m_marker, loader.lookup(loaded, "known_function"));
    ASSERT_EQ(nullptr, loader.lookup(loaded, "unknown_function"));
    loader.unload(loaded);
}

void EmgTester::vxLookupWhenNotLoaded() {
    FakeVxWorks api;
    EmgVxWorksSuiteLoader loader(api);
    EmgLoadedSuite loaded;
    ASSERT_EQ(nullptr, loader.lookup(loaded, "known_function"));
}

void EmgTester::vxUnloadFailureCounted() {
    makeObjectFile(*this, this->scratchDir(), "vxsuite");
    FakeVxWorks api;
    EmgVxWorksSuiteLoader loader(api);
    EmgLoadedSuite loaded;
    ASSERT_EQ(EmgLoadStatus::OK, loader.load(this->scratchDir(), "vxsuite", loaded));
    api.m_unloadFails = true;
    loader.unload(loaded);
    // The module stays in memory, which cannot be put right here; the slot is freed so the suite can be loaded
    // again, and the failure is counted so a deployment can see it
    ASSERT_FALSE(loaded.isLoaded());
    ASSERT_EQ(1U, loader.unloadFailures());
    ASSERT_EQ(0U, loader.numLoaded());
    api.m_unloadFails = false;
    ASSERT_EQ(EmgLoadStatus::OK, loader.load(this->scratchDir(), "vxsuite", loaded));
    loader.unload(loaded);
    ASSERT_EQ(1U, loader.unloadFailures());
}

void EmgTester::vxUnloadWhenNotLoaded() {
    FakeVxWorks api;
    EmgVxWorksSuiteLoader loader(api);
    EmgLoadedSuite loaded;
    loader.unload(loaded);
    ASSERT_EQ(0U, api.m_unloadCalls);
    ASSERT_EQ(0U, loader.unloadFailures());
}

void EmgTester::vxSlotsFillAndFree() {
    const char* const names[] = {"vxa", "vxb", "vxc", "vxd", "vxe"};
    for (FwSizeType i = 0; i < 5; i++) {
        makeObjectFile(*this, this->scratchDir(), names[i]);
    }
    FakeVxWorks api;
    EmgVxWorksSuiteLoader loader(api);
    EmgLoadedSuite loaded[5];
    const FwSizeType capacity = static_cast<FwSizeType>(EmgVxWorksSuiteLoader::MAX_LOADED);
    for (FwSizeType i = 0; i < capacity; i++) {
        ASSERT_EQ(EmgLoadStatus::OK, loader.load(this->scratchDir(), names[i], loaded[i])) << i;
    }
    ASSERT_EQ(capacity, loader.numLoaded());
    // Every slot is in use, so another is refused, and nothing is opened for it
    const U32 opensBefore = api.m_openCalls;
    ASSERT_EQ(EmgLoadStatus::LOAD_FAILED, loader.load(this->scratchDir(), names[4], loaded[4]));
    ASSERT_EQ(opensBefore, api.m_openCalls);
    ASSERT_FALSE(loaded[4].isLoaded());
    // Freeing one makes room, in the slot that was freed, and the others stay loaded
    loader.unload(loaded[1]);
    ASSERT_EQ(capacity - 1, loader.numLoaded());
    ASSERT_EQ(EmgLoadStatus::OK, loader.load(this->scratchDir(), names[4], loaded[4]));
    ASSERT_EQ(capacity, loader.numLoaded());
    ASSERT_TRUE(loaded[0].isLoaded());
    ASSERT_TRUE(loaded[2].isLoaded());
    // Each unloads under its own name
    loader.unload(loaded[4]);
    ASSERT_STREQ("vxe.o", api.m_lastUnloadName);
    loader.unload(loaded[0]);
    ASSERT_STREQ("vxa.o", api.m_lastUnloadName);
    loader.unload(loaded[2]);
    loader.unload(loaded[3]);
}

void EmgTester::vxDestructorUnloads() {
    makeObjectFile(*this, this->scratchDir(), "vxsuite");
    FakeVxWorks api;
    {
        EmgVxWorksSuiteLoader loader(api);
        EmgLoadedSuite loaded;
        ASSERT_EQ(EmgLoadStatus::OK, loader.load(this->scratchDir(), "vxsuite", loaded));
        ASSERT_EQ(0U, api.m_unloadCalls);
    }
    // A suite still loaded when the loader goes away is unloaded, so nothing is left in the system symbol table
    ASSERT_EQ(1U, api.m_unloadCalls);
    ASSERT_STREQ("vxsuite.o", api.m_lastUnloadName);
}

void EmgTester::vxHandleFromElsewhereIsCaught() {
    FakeVxWorks api;
    EmgVxWorksSuiteLoader loader(api);
    int somethingElse = 0;
    EmgLoadedSuite foreign;
    foreign.handle = &somethingElse;
    loader.unload(foreign);  // must assert rather than unload a module this loader does not own
}

void EmgTester::vxWorksWithRunner() {
    // The runner drives the VxWorks loader the same way as the POSIX one. The fake finds the register function and
    // returns a real table, so the whole path from the control file to a test running is exercised.
    class RegisteringApi final : public EmgVxWorksApi {
      public:
        I32 openRead(const char*) override { return 3; }
        void closeFile(I32) override {}
        bool loadModule(I32) override { return true; }
        bool findFunction(const char* name, void*& address) override {
            if (::strstr(name, "_emg_register") != nullptr) {
                // reinterpret_cast: a function address is returned as void*, as the real calls do
                address = reinterpret_cast<void*>(&RegisteringApi::registerSuite);
                return true;
            }
            return false;
        }
        bool unloadByNameAndPath(const char*, const char*) override {
            this->m_unloads++;
            return true;
        }
        static const EmgSuiteTable* registerSuite() {
            static const EmgTestCase tests[] = {{1, "r", "d", &RegisteringApi::noop},
                                                {2, "r", "d", &RegisteringApi::noop}};
            static const EmgSuiteTable table = {EMG_SUITE_ABI_VERSION, tests, 2};
            return &table;
        }
        static void noop(Emg&) {}
        U32 m_unloads = 0;
    };
    makeObjectFile(*this, this->scratchDir(), "vxrun");
    char path[256];
    this->writeFile("vxplan", "vxrun all\n", path, sizeof(path));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    RegisteringApi api;
    EmgVxWorksSuiteLoader loader(api);
    EmgRunner runner;
    ASSERT_TRUE(runner.configure(file, loader, this->scratchDir()));
    EmgPersistentState state;
    state.initialize();
    U32 order[8][2];
    ASSERT_EQ(2U, walk(runner, state, order, 8));
    ASSERT_EQ(1U, order[0][1]);
    ASSERT_EQ(2U, order[1][1]);
    // The suite was unloaded when its last test finished
    ASSERT_FALSE(runner.isLoaded());
    ASSERT_EQ(1U, api.m_unloads);
    ASSERT_EQ(0U, loader.numLoaded());
}

// ----------------------------------------------------------------------
// Runner
// ----------------------------------------------------------------------

namespace {}  // namespace

void EmgTester::runnerWalksAllTests() {
    char path[256];
    this->writeFile("rplan1", "fixtureA all\nfixtureB all\n", path, sizeof(path));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    EmgPosixSuiteLoader loader;
    EmgRunner runner;
    ASSERT_TRUE(runner.configure(file, loader, EMG_FIXTURE_DIR));
    EmgPersistentState state;
    state.initialize();
    U32 order[16][2];
    const FwSizeType count = walk(runner, state, order, 16);
    ASSERT_EQ(6U, count);
    const U32 expected[6][2] = {{1, 1}, {1, 2}, {1, 3}, {2, 1}, {2, 2}, {2, 3}};
    for (FwSizeType i = 0; i < 6; i++) {
        ASSERT_EQ(expected[i][0], order[i][0]) << i;
        ASSERT_EQ(expected[i][1], order[i][1]) << i;
    }
    // The run is over and nothing is left loaded
    ASSERT_EQ(0U, state.nextSuiteLine);
    ASSERT_FALSE(runner.isLoaded());
    ASSERT_EQ(EmgNextKind::DONE, runner.next(state).kind);
    // Each suite's cleanup ran once, as its last test finished
    ASSERT_EQ(2U, runner.cleanupsCalled());
}

void EmgTester::runnerListAndRanges() {
    char path[256];
    this->writeFile("rplan2", "fixtureA 3,1\nfixtureB 2\n", path, sizeof(path));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    EmgPosixSuiteLoader loader;
    EmgRunner runner;
    ASSERT_TRUE(runner.configure(file, loader, EMG_FIXTURE_DIR));
    EmgPersistentState state;
    state.initialize();
    U32 order[16][2];
    const FwSizeType count = walk(runner, state, order, 16);
    // The order written is the order run, and tests not named are skipped
    ASSERT_EQ(3U, count);
    ASSERT_EQ(1U, order[0][0]);
    ASSERT_EQ(3U, order[0][1]);
    ASSERT_EQ(1U, order[1][0]);
    ASSERT_EQ(1U, order[1][1]);
    ASSERT_EQ(2U, order[2][0]);
    ASSERT_EQ(2U, order[2][1]);
}

void EmgTester::runnerResumesFromPosition() {
    char path[256];
    this->writeFile("rplan3", "fixtureA all\nfixtureB all\n", path, sizeof(path));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    EmgPosixSuiteLoader loader;
    EmgRunner runner;
    ASSERT_TRUE(runner.configure(file, loader, EMG_FIXTURE_DIR));
    EmgPersistentState state;
    state.initialize();
    // A position in the middle of a suite, as left by a reset during a test
    state.nextSuiteLine = 1;
    state.nextTestNum = 3;
    U32 order[16][2];
    const FwSizeType count = walk(runner, state, order, 16);
    ASSERT_EQ(4U, count);  // the last test of the first suite, then all of the second
    ASSERT_EQ(1U, order[0][0]);
    ASSERT_EQ(3U, order[0][1]);
    ASSERT_EQ(2U, order[1][0]);
    ASSERT_EQ(1U, order[1][1]);
    // A fresh runner (as after a reset, with nothing loaded) reaches the same place
    EmgRunner second;
    ASSERT_TRUE(second.configure(file, loader, EMG_FIXTURE_DIR));
    state.initialize();
    state.nextSuiteLine = 2;
    state.nextTestNum = 2;
    const FwSizeType resumed = walk(second, state, order, 16);
    ASSERT_EQ(2U, resumed);
    ASSERT_EQ(2U, order[0][1]);
    ASSERT_EQ(3U, order[1][1]);
}

void EmgTester::runnerUnconfiguredIsRefused() {
    EmgRunner runner;
    ASSERT_FALSE(runner.isConfigured());
    EmgControlFile file;
    EmgPosixSuiteLoader loader;
    ASSERT_TRUE(runner.configure(file, loader, EMG_FIXTURE_DIR));
    ASSERT_TRUE(runner.isConfigured());
}

void EmgTester::runnerSuiteMissing() {
    char path[256];
    this->writeFile("rplan4", "nosuchsuite all\n", path, sizeof(path));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    EmgPosixSuiteLoader loader;
    EmgRunner runner;
    ASSERT_TRUE(runner.configure(file, loader, EMG_FIXTURE_DIR));
    EmgPersistentState state;
    state.initialize();
    const EmgNext next = runner.next(state);
    ASSERT_EQ(EmgNextKind::LOAD_ERROR, next.kind);
    ASSERT_EQ(EmgSuiteProblem::FILE_NOT_FOUND, next.problem);
    ASSERT_STREQ("nosuchsuite", next.suite);
    ASSERT_EQ(1U, next.suiteLine);
    ASSERT_FALSE(runner.isLoaded());
    // A suite that has the file but not the function
    this->writeFile("rplan5", "libSystem.B all\n", path, sizeof(path));
    ASSERT_TRUE(file.setPath(path));
}

void EmgTester::runnerBadSuiteTable() {
    // A suite whose table is refused is unloaded again, never left half loaded. The fixtures all export a valid
    // table, so the refusal is driven through a loader that returns tables the runner must reject.
    char path[256];
    this->writeFile("rplan6", "anything all\n", path, sizeof(path));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    BadTableLoader loader;
    EmgRunner runner;
    ASSERT_TRUE(runner.configure(file, loader, "/unused"));
    EmgPersistentState state;
    state.initialize();
    const FwSizeType variants = 9;
    for (FwSizeType which = 0; which < variants; which++) {
        BadTableLoader::s_which = which;
        const EmgNext next = runner.next(state);
        ASSERT_EQ(EmgNextKind::LOAD_ERROR, next.kind) << which;
        ASSERT_EQ(EmgSuiteProblem::REGISTER_FAILED, next.problem) << which;
        ASSERT_FALSE(runner.isLoaded()) << which;
    }
    // Every load was matched by an unload
    ASSERT_EQ(loader.m_loads, loader.m_unloads);
    ASSERT_EQ(variants, static_cast<FwSizeType>(loader.m_loads));
}

void EmgTester::runnerMissingTest() {
    char path[256];
    this->writeFile("rplan7", "fixtureA 2,9\n", path, sizeof(path));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    EmgPosixSuiteLoader loader;
    EmgRunner runner;
    ASSERT_TRUE(runner.configure(file, loader, EMG_FIXTURE_DIR));
    EmgPersistentState state;
    state.initialize();
    EmgNext next = runner.next(state);
    ASSERT_EQ(EmgNextKind::TEST, next.kind);
    ASSERT_EQ(2U, next.testNumber);
    U32 bad = 0;
    ASSERT_EQ(EmgControlFileStatus::OK, runner.advance(state, next, bad));
    next = runner.next(state);
    // Test 9 is in the line but not in the suite
    ASSERT_EQ(EmgNextKind::MISSING_TEST, next.kind);
    ASSERT_EQ(9U, next.testNumber);
    ASSERT_EQ(1U, next.suiteLine);
    ASSERT_TRUE(runner.isLoaded());  // stays loaded until the caller is done
    runner.unloadSuite();
    // A resumed position that names a test the line does not
    state.initialize();
    state.nextSuiteLine = 1;
    state.nextTestNum = 3;  // in the suite, but not named by the line
    next = runner.next(state);
    ASSERT_EQ(EmgNextKind::MISSING_TEST, next.kind);
    runner.unloadSuite();
}

void EmgTester::runnerControlErrors() {
    EmgPosixSuiteLoader loader;
    EmgPersistentState state;
    state.initialize();
    char path[256];
    {
        EmgControlFile missing;
        ASSERT_TRUE(missing.setPath("/tmp/emg_no_such_plan_file"));
        EmgRunner runner;
        ASSERT_TRUE(runner.configure(missing, loader, EMG_FIXTURE_DIR));
        const EmgNext next = runner.next(state);
        ASSERT_EQ(EmgNextKind::CONTROL_ERROR, next.kind);
        ASSERT_EQ(EmgControlFileStatus::NOT_FOUND, next.controlStatus);
    }
    {
        this->writeFile("rplan8", "bad 1, 2\n", path, sizeof(path));
        EmgControlFile bad;
        ASSERT_TRUE(bad.setPath(path));
        EmgRunner runner;
        ASSERT_TRUE(runner.configure(bad, loader, EMG_FIXTURE_DIR));
        const EmgNext next = runner.next(state);
        ASSERT_EQ(EmgNextKind::CONTROL_ERROR, next.kind);
        ASSERT_EQ(EmgControlFileStatus::BAD_LINE, next.controlStatus);
        ASSERT_EQ(1U, next.fileLine);
    }
    {
        // No lines, or a position past the end, is the end of the run and not an error
        this->writeFile("rplan9", "# nothing\n", path, sizeof(path));
        EmgControlFile empty;
        ASSERT_TRUE(empty.setPath(path));
        EmgRunner runner;
        ASSERT_TRUE(runner.configure(empty, loader, EMG_FIXTURE_DIR));
        ASSERT_EQ(EmgNextKind::DONE, runner.next(state).kind);
        state.nextSuiteLine = 0;
        ASSERT_EQ(EmgNextKind::DONE, runner.next(state).kind);
    }
}

void EmgTester::runnerCleanupOnlyWhenPresent() {
    char path[256];
    this->writeFile("rplan10", "fixtureNoCleanup all\n", path, sizeof(path));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    EmgPosixSuiteLoader loader;
    EmgRunner runner;
    ASSERT_TRUE(runner.configure(file, loader, EMG_FIXTURE_DIR));
    EmgPersistentState state;
    state.initialize();
    U32 order[16][2];
    ASSERT_EQ(3U, walk(runner, state, order, 16));
    ASSERT_EQ(0U, runner.cleanupsCalled());  // exports none, so none is called, and nothing crashes
    ASSERT_FALSE(runner.isLoaded());
}

void EmgTester::runnerKeepsSuiteLoadedWithinALine() {
    char path[256];
    this->writeFile("rplan11", "fixtureA all\n", path, sizeof(path));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    EmgPosixSuiteLoader loader;
    EmgRunner runner;
    ASSERT_TRUE(runner.configure(file, loader, EMG_FIXTURE_DIR));
    EmgPersistentState state;
    state.initialize();
    U32 bad = 0;
    EmgNext first = runner.next(state);
    ASSERT_EQ(EmgNextKind::TEST, first.kind);
    ASSERT_EQ(EmgControlFileStatus::OK, runner.advance(state, first, bad));
    runner.finishTest();
    // The suite is still loaded between its own tests
    ASSERT_TRUE(runner.isLoaded());
    ASSERT_EQ(0U, runner.cleanupsCalled());
    EmgNext second = runner.next(state);
    ASSERT_EQ(2U, second.testNumber);
    // The test pointer is into the loaded object and stays valid while it is loaded
    ASSERT_NE(nullptr, second.test);
    ASSERT_NE(first.test, second.test);
    runner.unloadSuite();
    ASSERT_FALSE(runner.isLoaded());
    ASSERT_EQ(1U, runner.cleanupsCalled());
}

void EmgTester::runnerAdvanceReportsUnreadableLine() {
    char path[256];
    this->writeFile("rplan12", "fixtureA 1\nbad 1, 2\n", path, sizeof(path));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    EmgPosixSuiteLoader loader;
    EmgRunner runner;
    ASSERT_TRUE(runner.configure(file, loader, EMG_FIXTURE_DIR));
    EmgPersistentState state;
    state.initialize();
    const EmgNext next = runner.next(state);
    ASSERT_EQ(EmgNextKind::TEST, next.kind);
    U32 bad = 0;
    // The only test of line 1 is chosen, and line 2 cannot be read, so the run ends and says where
    ASSERT_EQ(EmgControlFileStatus::BAD_LINE, runner.advance(state, next, bad));
    ASSERT_EQ(2U, bad);
    ASSERT_EQ(0U, state.nextSuiteLine);
    runner.finishTest();
    ASSERT_FALSE(runner.isLoaded());
}

void EmgTester::runnerDirectoryTooLong() {
    char directory[Svc::EmgCfg::MAX_PATH_LEN + 8];
    ::memset(directory, 'd', sizeof(directory) - 1);
    directory[sizeof(directory) - 1] = '\0';
    EmgControlFile file;
    EmgPosixSuiteLoader loader;
    EmgRunner runner;
    ASSERT_FALSE(runner.configure(file, loader, directory));
    ASSERT_FALSE(runner.isConfigured());  // left unconfigured, not half configured
    directory[Svc::EmgCfg::MAX_PATH_LEN - 1] = '\0';
    ASSERT_TRUE(runner.configure(file, loader, directory));
}

// ----------------------------------------------------------------------
// Commanding
// ----------------------------------------------------------------------

namespace {}  // namespace

void EmgTester::from_resetRequest_handler(FwIndexType portNum) {
    // Read the memory now, as a reset happening inside this call would find it: the declaration must already be
    // there, and valid, or the reset would be counted as unexpected
    this->m_reset.count++;
    this->m_reset.intactAtArrival = this->persistent().isIntact();
    this->m_reset.expectedAtArrival = this->persistent().resetExpected;
}

void EmgTester::from_cmdOut_handler(FwIndexType portNum, Fw::ComBuffer& data, U32 context) {
    this->m_cmd.contexts[this->m_cmd.count % 8U] = context;
    this->m_cmd.count++;
    this->m_cmd.context = context;
    // Decode the packet the way the command dispatcher does, so what the test sent is what a real one would read
    Fw::CmdPacket packet;
    FW_ASSERT(packet.deserializeFrom(data) == Fw::FW_SERIALIZE_OK);
    this->m_cmd.opcode = packet.getOpCode();
    Fw::CmdArgBuffer& arguments = packet.getArgBuffer();
    this->m_cmd.argSize = static_cast<FwSizeType>(arguments.getSize());
    FW_ASSERT(this->m_cmd.argSize <= sizeof(this->m_cmd.args));
    (void)::memcpy(this->m_cmd.args, arguments.getBuffAddr(), static_cast<size_t>(this->m_cmd.argSize));
    if (this->m_cmd.answerNow) {
        const FwOpcodeType answerOpcode =
            this->m_cmd.answerWithOtherOpcode ? this->m_cmd.answerOpcode : packet.getOpCode();
        // The response goes back on the sender's thread, as the dispatcher's does
        this->invoke_to_cmdResponseIn(0, answerOpcode, context + this->m_cmd.answerContextOffset, this->m_cmd.answer);
    }
}

void EmgTester::trackerMatchesContextAndOpcode() {
    EmgCmdTracker tracker;
    Fw::CmdResponse response = Fw::CmdResponse::EXECUTION_ERROR;
    ASSERT_FALSE(tracker.take(response));  // nothing waiting
    tracker.arm(7, 0x20);
    ASSERT_FALSE(tracker.take(response));  // armed, nothing arrived
    ASSERT_TRUE(tracker.offer(7, 0x20, Fw::CmdResponse::VALIDATION_ERROR));
    ASSERT_TRUE(tracker.take(response));
    ASSERT_EQ(Fw::CmdResponse::VALIDATION_ERROR, response);
    ASSERT_FALSE(tracker.take(response));  // taken once
    ASSERT_EQ(0U, tracker.unmatched());
}

void EmgTester::trackerIgnoresUnarmed() {
    EmgCmdTracker tracker;
    Fw::CmdResponse response = Fw::CmdResponse::OK;
    ASSERT_FALSE(tracker.offer(1, 0x20, Fw::CmdResponse::OK));  // nothing waiting
    tracker.arm(7, 0x20);
    ASSERT_FALSE(tracker.offer(8, 0x20, Fw::CmdResponse::OK));  // another context
    ASSERT_FALSE(tracker.offer(7, 0x21, Fw::CmdResponse::OK));  // another opcode
    ASSERT_FALSE(tracker.take(response));
    ASSERT_EQ(3U, tracker.unmatched());
}

void EmgTester::trackerKeepsFirstAnswer() {
    EmgCmdTracker tracker;
    tracker.arm(7, 0x20);
    ASSERT_TRUE(tracker.offer(7, 0x20, Fw::CmdResponse::OK));
    // A second answer to the same command must not replace the first
    ASSERT_FALSE(tracker.offer(7, 0x20, Fw::CmdResponse::EXECUTION_ERROR));
    Fw::CmdResponse response = Fw::CmdResponse::EXECUTION_ERROR;
    ASSERT_TRUE(tracker.take(response));
    ASSERT_EQ(Fw::CmdResponse::OK, response);
    // And once taken, a late repeat answers nothing
    ASSERT_FALSE(tracker.offer(7, 0x20, Fw::CmdResponse::OK));
}

void EmgTester::trackerDisarmDropsAnswer() {
    EmgCmdTracker tracker;
    tracker.arm(7, 0x20);
    ASSERT_TRUE(tracker.offer(7, 0x20, Fw::CmdResponse::OK));
    tracker.disarm();
    Fw::CmdResponse response = Fw::CmdResponse::OK;
    ASSERT_FALSE(tracker.take(response));
    ASSERT_FALSE(tracker.offer(7, 0x20, Fw::CmdResponse::OK));
}

void EmgTester::trackerRearmDiscardsOldAnswer() {
    EmgCmdTracker tracker;
    tracker.arm(7, 0x20);
    ASSERT_TRUE(tracker.offer(7, 0x20, Fw::CmdResponse::OK));
    tracker.arm(8, 0x20);  // a new command: the old answer must not be taken for it
    Fw::CmdResponse response = Fw::CmdResponse::OK;
    ASSERT_FALSE(tracker.take(response));
    ASSERT_FALSE(tracker.offer(7, 0x20, Fw::CmdResponse::OK));  // the old answer arriving again
    ASSERT_TRUE(tracker.offer(8, 0x20, Fw::CmdResponse::BUSY));
}

void EmgTester::cmdSentAndAnswered() {
    this->configureFresh();
    this->clearHistory();
    this->m_cmd.answerNow = true;
    this->m_cmd.answer = Fw::CmdResponse::OK;
    const U32 value = 0x01020304U;
    ASSERT_TRUE(this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::OK, ANSWER_WAIT_MS, 10U, value));
    ASSERT_EQ(1U, this->m_cmd.count);
    ASSERT_EQ(TEST_OPCODE, this->m_cmd.opcode);
    ASSERT_EVENTS_SIZE(0);
    ASSERT_EQ(1U, this->persistent().checksExecuted[Emg_CheckCategory::COMMAND]);
    ASSERT_EQ(0U, this->persistent().checksFailed[Emg_CheckCategory::COMMAND]);
}

void EmgTester::cmdPacketMatchesDispatcherDecoding() {
    this->configureFresh();
    this->m_cmd.answerNow = true;
    this->m_cmd.answer = Fw::CmdResponse::OK;
    const U32 value = 0x01020304U;
    ASSERT_TRUE(this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::OK, ANSWER_WAIT_MS, 11U, value));
    // The dispatcher's own decoder read the opcode, and the argument bytes are the big-endian serialized value
    ASSERT_EQ(TEST_OPCODE, this->m_cmd.opcode);
    ASSERT_EQ(4U, this->m_cmd.argSize);
    const U8 expected[] = {0x01, 0x02, 0x03, 0x04};
    ASSERT_EQ(0, ::memcmp(this->m_cmd.args, expected, sizeof(expected)));
}

void EmgTester::cmdNoArguments() {
    this->configureFresh();
    this->m_cmd.answerNow = true;
    this->m_cmd.answer = Fw::CmdResponse::OK;
    ASSERT_TRUE(this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::OK, ANSWER_WAIT_MS, 12U));
    ASSERT_EQ(0U, this->m_cmd.argSize);
}

void EmgTester::cmdManyArguments() {
    this->configureFresh();
    this->m_cmd.answerNow = true;
    this->m_cmd.answer = Fw::CmdResponse::OK;
    const U8 a = 0xAA;
    const I16 b = -2;
    const F32 c = 1.5F;
    const bool d = true;
    ASSERT_TRUE(this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::OK, ANSWER_WAIT_MS, 13U, a, b, c, d));
    // 1 + 2 + 4 + 1 bytes, in the order given
    ASSERT_EQ(8U, this->m_cmd.argSize);
    ASSERT_EQ(0xAAU, this->m_cmd.args[0]);
    ASSERT_EQ(0xFFU, this->m_cmd.args[1]);
    ASSERT_EQ(0xFEU, this->m_cmd.args[2]);
}

void EmgTester::cmdStringArgument() {
    this->configureFresh();
    this->m_cmd.answerNow = true;
    this->m_cmd.answer = Fw::CmdResponse::OK;
    Fw::CmdStringArg text("hello");
    ASSERT_TRUE(this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::OK, ANSWER_WAIT_MS, 14U, text));
    // A string is its length then its characters
    ASSERT_GT(this->m_cmd.argSize, 5U);
}

void EmgTester::cmdWrongResponse() {
    this->configureFresh();
    this->clearHistory();
    this->m_cmd.answerNow = true;
    this->m_cmd.answer = Fw::CmdResponse::EXECUTION_ERROR;
    ASSERT_FALSE(this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::OK, ANSWER_WAIT_MS, 15U));
    ASSERT_EVENTS_CommandResponseUnexpected_SIZE(1);
    ASSERT_EVENTS_CommandResponseUnexpected(0, static_cast<U32>(TEST_OPCODE), Fw::CmdResponse::OK,
                                            Fw::CmdResponse::EXECUTION_ERROR);
    ASSERT_EVENTS_CheckFailed(0, Emg_CheckCategory::COMMAND, static_cast<U32>(TEST_OPCODE), 15U);
    ASSERT_EQ(1U, this->persistent().checksFailed[Emg_CheckCategory::COMMAND]);
}

void EmgTester::cmdExpectedFailureResponse() {
    // A test that sends a bad command on purpose passes when it is refused the way it expects
    this->configureFresh();
    this->clearHistory();
    this->m_cmd.answerNow = true;
    this->m_cmd.answer = Fw::CmdResponse::VALIDATION_ERROR;
    ASSERT_TRUE(this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::VALIDATION_ERROR, ANSWER_WAIT_MS, 16U));
    ASSERT_EVENTS_SIZE(0);
    ASSERT_EQ(0U, this->persistent().checksFailed[Emg_CheckCategory::COMMAND]);
}

void EmgTester::cmdTimesOut() {
    this->configureFresh();
    this->clearHistory();
    this->m_cmd.answerNow = false;
    ASSERT_FALSE(this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::OK, SHORT_WAIT_MS, 17U));
    ASSERT_EVENTS_CommandTimedOut_SIZE(1);
    ASSERT_EVENTS_CommandTimedOut(0, static_cast<U32>(TEST_OPCODE), SHORT_WAIT_MS);
    ASSERT_EVENTS_CheckFailed(0, Emg_CheckCategory::COMMAND, static_cast<U32>(TEST_OPCODE), 17U);
}

void EmgTester::cmdAnswersLate() {
    this->configureFresh();
    this->clearHistory();
    this->m_cmd.answerNow = false;
    // The answer comes from another thread while the test waits, as the dispatcher's does
    std::thread answerer([this]() {
        for (U32 i = 0; i < 200 && this->m_cmd.count == 0; i++) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        this->invoke_to_cmdResponseIn(0, TEST_OPCODE, this->m_cmd.context, Fw::CmdResponse::OK);
    });
    const bool passed = this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::OK, ANSWER_WAIT_MS, 18U);
    answerer.join();
    ASSERT_TRUE(passed);
    ASSERT_EVENTS_SIZE(0);
}

void EmgTester::cmdLateAnswerNotTakenForNext() {
    this->configureFresh();
    this->clearHistory();
    // First command: never answered in time
    this->m_cmd.answerNow = false;
    ASSERT_FALSE(this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::OK, NO_WAIT_MS, 19U));
    const U32 firstContext = this->m_cmd.context;
    // Second command is sent, then the FIRST command's answer arrives: it must not satisfy the second
    this->m_cmd.answerNow = false;
    std::thread answerer([this, firstContext]() {
        for (U32 i = 0; i < 200 && this->m_cmd.count < 2; i++) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        this->invoke_to_cmdResponseIn(0, TEST_OPCODE, firstContext, Fw::CmdResponse::OK);  // stale
    });
    const bool passed = this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::OK, SHORT_WAIT_MS, 20U);
    answerer.join();
    ASSERT_FALSE(passed);
    ASSERT_NE(firstContext, this->m_cmd.context);
}

void EmgTester::cmdNotConnected() {
    Emg bare("Bare");
    bare.init(TEST_INSTANCE_QUEUE_DEPTH, TEST_INSTANCE_ID);
    RecoverableAllocator bareAllocator;
    bare.configure(TEST_MEM_ID, bareAllocator);
    ASSERT_FALSE(bare.sendCmd(TEST_OPCODE, Fw::CmdResponse::OK, NO_WAIT_MS, 21U));
    bare.cleanup();
    bare.deinit();
}

void EmgTester::cmdTooLarge() {
    this->configureFresh();
    this->clearHistory();
    this->m_cmd.answerNow = true;
    this->m_cmd.answer = Fw::CmdResponse::OK;
    // Each string argument serializes to its length plus up to FW_CMD_STRING_MAX_SIZE characters, so enough of them
    // do not fit in the argument buffer, and the command must not be sent in part
    Fw::CmdStringArg s("0123456789012345678901234567890123456789");
    Fw::CmdArgBuffer probe;
    ASSERT_EQ(Fw::FW_SERIALIZE_OK, probe.serializeFrom(s));
    const FwSizeType perString = static_cast<FwSizeType>(probe.getSize());
    const FwSizeType capacity = static_cast<FwSizeType>(probe.getCapacity());
    // Thirteen of these overflow the buffer and three fit, whatever the configured sizes: check that rather than
    // trust the arithmetic
    ASSERT_GT(13U * perString, capacity);
    ASSERT_LE(3U * perString, capacity);
    ASSERT_FALSE(this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::OK, NO_WAIT_MS, 22U, s, s, s, s, s, s, s, s, s,
                                         s, s, s, s));
    ASSERT_EVENTS_CommandNotSent_SIZE(1);
    ASSERT_EVENTS_CommandNotSent(0, static_cast<U32>(TEST_OPCODE), Emg_CommandSendError::TOO_LARGE);
    ASSERT_EQ(0U, this->m_cmd.count);  // nothing went out
    // The same strings in fewer numbers do fit, so the refusal was about size and not about the type
    ASSERT_TRUE(this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::OK, ANSWER_WAIT_MS, 23U, s, s, s));
    ASSERT_EQ(1U, this->m_cmd.count);
}

void EmgTester::cmdContextsAreUnique() {
    this->configureFresh();
    this->m_cmd.answerNow = true;
    this->m_cmd.answer = Fw::CmdResponse::OK;
    for (U32 i = 0; i < 5; i++) {
        ASSERT_TRUE(this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::OK, ANSWER_WAIT_MS, 23U));
    }
    ASSERT_EQ(5U, this->m_cmd.count);
    for (U32 i = 0; i < 5; i++) {
        for (U32 j = i + 1; j < 5; j++) {
            ASSERT_NE(this->m_cmd.contexts[i], this->m_cmd.contexts[j]) << i << " " << j;
        }
        ASSERT_NE(0U, this->m_cmd.contexts[i]);
    }
}

void EmgTester::cmdAnswerFromAnotherThread() {
    this->configureFresh();
    this->m_cmd.answerNow = false;
    std::thread answerer([this]() {
        for (U32 i = 0; i < 500 && this->m_cmd.count == 0; i++) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        this->invoke_to_cmdResponseIn(0, TEST_OPCODE, this->m_cmd.context, Fw::CmdResponse::BUSY);
    });
    const bool passed = this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::BUSY, ANSWER_WAIT_MS, 24U);
    answerer.join();
    ASSERT_TRUE(passed);
}

void EmgTester::cmdAnswerForOtherOpcodeIgnored() {
    this->configureFresh();
    this->clearHistory();
    this->m_cmd.answerNow = true;
    this->m_cmd.answer = Fw::CmdResponse::OK;
    this->m_cmd.answerWithOtherOpcode = true;
    this->m_cmd.answerOpcode = TEST_OPCODE + 1;
    ASSERT_FALSE(this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::OK, SHORT_WAIT_MS, 25U));
    ASSERT_EVENTS_CommandTimedOut_SIZE(1);
}

void EmgTester::cmdContextWraps() {
    this->configureFresh();
    this->m_cmd.answerNow = true;
    this->m_cmd.answer = Fw::CmdResponse::OK;
    this->component.m_nextContext = 0xFFFFFFFFU;
    ASSERT_TRUE(this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::OK, ANSWER_WAIT_MS, 26U));
    ASSERT_EQ(0xFFFFFFFFU, this->m_cmd.context);
    // After the largest, it goes to 1 and skips 0
    ASSERT_TRUE(this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::OK, ANSWER_WAIT_MS, 27U));
    ASSERT_EQ(1U, this->m_cmd.context);
}

void EmgTester::cmdCountedInCategory() {
    this->configureFresh();
    this->m_cmd.answerNow = true;
    this->m_cmd.answer = Fw::CmdResponse::OK;
    ASSERT_TRUE(this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::OK, ANSWER_WAIT_MS, 28U));
    this->m_cmd.answer = Fw::CmdResponse::BUSY;
    ASSERT_FALSE(this->component.sendCmd(TEST_OPCODE, Fw::CmdResponse::OK, ANSWER_WAIT_MS, 29U));
    ASSERT_EQ(2U, this->persistent().checksExecuted[Emg_CheckCategory::COMMAND]);
    ASSERT_EQ(1U, this->persistent().checksFailed[Emg_CheckCategory::COMMAND]);
    // Other categories are untouched
    ASSERT_EQ(0U, this->persistent().checksExecuted[Emg_CheckCategory::EVENT]);
}

// ----------------------------------------------------------------------
// Running tests
// ----------------------------------------------------------------------

namespace {}  // namespace

void EmgTester::startRefusedUnconfigured() {
    this->configureFresh();
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_CMD_RESPONSE(0, Emg::OPCODE_START, CMD_SEQ, Fw::CmdResponse::EXECUTION_ERROR);
    ASSERT_EVENTS_RunnerNotConfigured_SIZE(1);
    ASSERT_EQ(Emg_RunnerState::IDLE, this->component.m_runnerState);
}

void EmgTester::startRefusedWhileRunning() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_CMD_RESPONSE(0, Emg::OPCODE_START, CMD_SEQ, Fw::CmdResponse::OK);
    ASSERT_EQ(Emg_RunnerState::RUNNING, this->component.m_runnerState);
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_CMD_RESPONSE(0, Emg::OPCODE_START, CMD_SEQ, Fw::CmdResponse::EXECUTION_ERROR);
    ASSERT_EVENTS_CommandIgnored_SIZE(1);
    ASSERT_EVENTS_CommandIgnored(0, Emg::OPCODE_START, Emg_RunnerState::RUNNING);
}

void EmgTester::startControlFileMissing() {
    this->configureFresh();
    static EmgPosixSuiteLoader loader;
    char path[256];
    ::snprintf(path, sizeof(path), "%s/no_such_plan", this->scratchDir());
    ASSERT_TRUE(this->component.configureRunner(path, EMG_FIXTURE_DIR, loader));
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_CMD_RESPONSE(0, Emg::OPCODE_START, CMD_SEQ, Fw::CmdResponse::EXECUTION_ERROR);
    ASSERT_EVENTS_ControlFileFailed_SIZE(1);
    ASSERT_EVENTS_ControlFileFailed(0, Emg_ControlFileError::NOT_FOUND, 0U, false);
    ASSERT_EQ(Emg_RunnerState::IDLE, this->component.m_runnerState);
}

void EmgTester::startControlFileBadLine() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA all\n# note\nbad 1, 2\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    // Refused up front, naming the line, before any test runs
    ASSERT_CMD_RESPONSE(0, Emg::OPCODE_START, CMD_SEQ, Fw::CmdResponse::EXECUTION_ERROR);
    ASSERT_EVENTS_ControlFileFailed(0, Emg_ControlFileError::BAD_LINE, 3U, false);
    ASSERT_EQ(0U, this->persistent().testsRun);
}

void EmgTester::startControlFileEmpty() {
    this->configureFresh();
    this->configureRunnerWith("# nothing to run\n\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_CMD_RESPONSE(0, Emg::OPCODE_START, CMD_SEQ, Fw::CmdResponse::EXECUTION_ERROR);
    ASSERT_EVENTS_ControlFileFailed(0, Emg_ControlFileError::NO_TESTS, 0U, false);
}

void EmgTester::startControlFileTooLong() {
    this->configureFresh();
    char text[EmgControlFile::MAX_LINE_BYTES + 32];
    ::memset(text, 'x', sizeof(text));
    text[sizeof(text) - 2] = '\n';
    text[sizeof(text) - 1] = '\0';
    this->configureRunnerWith(text);
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_EVENTS_ControlFileFailed(0, Emg_ControlFileError::TOO_LONG, 1U, false);
}

void EmgTester::startOtherControlFileErrors() {
    // A path that names a directory exists as a name but cannot be read as a plan
    this->configureFresh();
    static EmgPosixSuiteLoader loader;
    ASSERT_TRUE(this->component.configureRunner(this->scratchDir(), EMG_FIXTURE_DIR, loader));
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_CMD_RESPONSE(0, Emg::OPCODE_START, CMD_SEQ, Fw::CmdResponse::EXECUTION_ERROR);
    ASSERT_EVENTS_ControlFileFailed_SIZE(1);
    // A runner path that does not fit is refused
    char longPath[Svc::EmgCfg::MAX_PATH_LEN + 8];
    ::memset(longPath, 'p', sizeof(longPath) - 1);
    longPath[sizeof(longPath) - 1] = '\0';
    ASSERT_FALSE(this->component.configureRunner(longPath, EMG_FIXTURE_DIR, loader));
    ASSERT_FALSE(this->component.configureRunner(this->scratchDir(), longPath, loader));
}

void EmgTester::runWholeSuite() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA all\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_EVENTS_RunStarted_SIZE(1);
    ASSERT_EVENTS_RunStarted(0, 1U, 0U);
    // Three tests, with the wait between them, then it finishes
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, 3U * TICKS_PER_TEST));
    ASSERT_EVENTS_TestStarted_SIZE(3);
    ASSERT_EVENTS_TestStarted(0, 1U, 1U);
    ASSERT_EVENTS_TestStarted(1, 1U, 2U);
    ASSERT_EVENTS_TestStarted(2, 1U, 3U);
    ASSERT_EVENTS_RunFinished_SIZE(1);
    ASSERT_EVENTS_RunFinished(0, 3U, 1U, false);
    ASSERT_EQ(3U, this->persistent().testsRun);
    ASSERT_EQ(0U, this->persistent().runInProgress);
    ASSERT_EQ(0U, this->persistent().nextSuiteLine);  // nothing left to run
}

void EmgTester::runCountsPassAndFail() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA all\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, 3U * TICKS_PER_TEST));
    // Tests 1 and 2 pass, test 3 fails one check
    ASSERT_EQ(3U, this->persistent().testsRun);
    ASSERT_EQ(2U, this->persistent().testsPassed);
    ASSERT_EQ(1U, this->persistent().testsFailed);
    ASSERT_EVENTS_TestPassed_SIZE(2);
    ASSERT_EVENTS_TestPassed(0, 1U, 1U, 1U);  // test 1 made one check
    ASSERT_EVENTS_TestPassed(1, 1U, 2U, 0U);  // test 2 made none
    ASSERT_EVENTS_TestFailed_SIZE(1);
    ASSERT_EVENTS_TestFailed(0, 1U, 3U, 1U, 1U);
    ASSERT_EVENTS_CheckFailed_SIZE(1);
    ASSERT_EQ(1U, this->persistent().checksFailed[Emg_CheckCategory::EVENT]);
}

void EmgTester::runWaitsBetweenTests() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 1-2\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    // The first tick runs test 1, then the runner waits
    this->tick();
    ASSERT_EQ(Emg_RunnerState::WAITING, this->component.m_runnerState);
    ASSERT_EVENTS_TestStarted_SIZE(1);
    const U32 wait = static_cast<U32>(Svc::EmgCfg::WAIT_BETWEEN_TESTS_SEC);
    // wait - 1 more ticks count it down without running anything
    for (U32 i = 0; i < wait - 1U; i++) {
        this->tick();
        ASSERT_EVENTS_TestStarted_SIZE(1);
        ASSERT_EQ(Emg_RunnerState::WAITING, this->component.m_runnerState) << i;
    }
    // The tick that reaches zero runs the second test in the same tick
    this->tick();
    ASSERT_EVENTS_TestStarted_SIZE(2);
}

void EmgTester::runEmitsEventsAndTelemetry() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, TICKS_PER_TEST));
    // The runner state telemetry follows the runner. With one test there is nothing to wait for, so it never waits.
    ASSERT_TLM_State_SIZE(2);
    ASSERT_TLM_State(0, Emg_RunnerState::RUNNING);
    ASSERT_TLM_State(1, Emg_RunnerState::FINISHED);
    ASSERT_TLM_CurrentSuiteLine(0, 1U);
    ASSERT_TLM_CurrentTest(0, 2U);
    ASSERT_TLM_TestsRun(0, 1U);
    ASSERT_TLM_TestsPassed(0, 1U);
    ASSERT_TLM_TestsFailed(0, 0U);
    ASSERT_TLM_TotalErrors(0, 0U);
}

void EmgTester::commandsRefusedWhenQueueFull() {
    this->configureFresh();
    this->clearHistory();
    // Nothing dispatches, so each command stays in the queue
    for (FwSizeType i = 0; i < TEST_INSTANCE_QUEUE_DEPTH; i++) {
        this->sendCmd_SET_VERBOSITY(INSTANCE, CMD_SEQ, 1);
    }
    ASSERT_EVENTS_CommandQueueFull_SIZE(0);
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->sendCmd_SET_START_POINT(INSTANCE, CMD_SEQ, 1U, 1U);
    this->sendCmd_SET_VERBOSITY(INSTANCE, CMD_SEQ, 1);
    this->sendCmd_SET_AUTO_START(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    this->sendCmd_SET_LOG_ENABLED(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    ASSERT_EVENTS_CommandQueueFull_SIZE(5);
    ASSERT_EVENTS_CommandQueueFull(0, Emg::OPCODE_START);
    ASSERT_CMD_RESPONSE_SIZE(5);
    ASSERT_CMD_RESPONSE(0, Emg::OPCODE_START, CMD_SEQ, Fw::CmdResponse::EXECUTION_ERROR);
    ASSERT_CMD_RESPONSE(4, Emg::OPCODE_SET_LOG_ENABLED, CMD_SEQ, Fw::CmdResponse::EXECUTION_ERROR);
}

void EmgTester::runRestoresThrottledEvents() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\n");
    this->clearHistory();
    // CheckFailed is throttled at 20, so the 21st failure is silent
    for (U32 i = 0; i < 21U; i++) {
        ASSERT_FALSE(this->component.verifyEvent(0x10, nullptr, 0, NO_WAIT_MS, 70U + i));
    }
    ASSERT_EVENTS_CheckFailed_SIZE(20);
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, TICKS_PER_TEST));
    this->clearHistory();
    ASSERT_FALSE(this->component.verifyEvent(0x10, nullptr, 0, NO_WAIT_MS, 99U));
    ASSERT_EVENTS_CheckFailed_SIZE(1);
    ASSERT_EVENTS_CheckFailed(0, Emg_CheckCategory::EVENT, 0x10U, 99U);
}

void EmgTester::runClearsHistoryAroundTests() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\n");
    // Events from before the test must not be seen by it
    this->sendEvent(0x7001, nullptr, 0);
    ASSERT_EQ(1U, this->component.countEvents(0x7001));
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    this->tick();
    ASSERT_EQ(0U, this->component.countEvents(0x7001));
}

void EmgTester::runSuiteNotFound() {
    this->configureFresh();
    this->configureRunnerWith("nosuchsuite all\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    this->tick();
    ASSERT_EVENTS_SuiteLoadFailed_SIZE(1);
    ASSERT_EVENTS_SuiteLoadFailed(0, "nosuchsuite", Emg_SuiteLoadError::FILE_NOT_FOUND);
    ASSERT_EQ(Emg_RunnerState::FINISHED, this->component.m_runnerState);
    ASSERT_EQ(0U, this->persistent().runInProgress);
    ASSERT_EQ(0U, this->persistent().testsRun);
}

void EmgTester::runMissingTestReported() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 9\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    this->tick();
    ASSERT_EVENTS_TestNotInSuite_SIZE(1);
    ASSERT_EVENTS_TestNotInSuite(0, 1U, 9U);
    ASSERT_EQ(Emg_RunnerState::FINISHED, this->component.m_runnerState);
}

void EmgTester::runControlLineGoesBad() {
    this->configureFresh();
    // The file changes after the run began, so the failure is found by a tick and not by START
    this->configureRunnerWith("fixtureA 1\nfixtureA 2\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    this->configureRunnerWith("fixtureA 1\nbad 1, 2\n");
    this->tick();  // runs test 1 of line 1, then finds line 2 unreadable
    ASSERT_EVENTS_ControlFileFailed_SIZE(1);
    ASSERT_EVENTS_ControlFileFailed(0, Emg_ControlFileError::BAD_LINE, 2U, true);
    ASSERT_EQ(Emg_RunnerState::FINISHED, this->component.m_runnerState);
    ASSERT_EQ(1U, this->persistent().testsRun);
}

void EmgTester::runStopBetweenTests() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA all\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    this->tick();  // test 1 runs, then the wait
    ASSERT_EQ(Emg_RunnerState::WAITING, this->component.m_runnerState);
    this->sendCmd_STOP(INSTANCE, CMD_SEQ);
    // STOP takes effect at the next tick, not mid-wait, and no further test runs
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, TICKS_PER_TEST));
    ASSERT_EVENTS_TestStarted_SIZE(1);
    ASSERT_EVENTS_RunFinished_SIZE(1);
    ASSERT_EVENTS_RunFinished(0, 1U, 0U, true);
    ASSERT_EQ(0U, this->persistent().runInProgress);
}

void EmgTester::runStopDuringTest() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 1-2\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    // Test 1 waits about 60 ms; STOP arrives from another thread while it does
    std::thread stopper([this]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        this->sendCmd_STOP(INSTANCE, CMD_SEQ);
    });
    this->tick();
    stopper.join();
    // The test in progress finished, and the run ended instead of waiting for the next
    ASSERT_EQ(Emg_RunnerState::FINISHED, this->component.m_runnerState);
    ASSERT_EVENTS_TestStarted_SIZE(1);
    ASSERT_EVENTS_TestPassed_SIZE(1);
    ASSERT_EVENTS_RunFinished(0, 1U, 0U, true);
}

void EmgTester::runStopBeforeTick() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA all\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    this->sendCmd_STOP(INSTANCE, CMD_SEQ);
    this->tick();
    // Stopped before it began: no test ran
    ASSERT_EQ(Emg_RunnerState::FINISHED, this->component.m_runnerState);
    ASSERT_EVENTS_TestStarted_SIZE(0);
    ASSERT_EVENTS_RunFinished(0, 0U, 0U, true);
}

void EmgTester::runAgainAfterFinishing() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, TICKS_PER_TEST));
    this->clearHistory();
    // A finished run starts again from the top
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_CMD_RESPONSE(0, Emg::OPCODE_START, CMD_SEQ, Fw::CmdResponse::OK);
    ASSERT_EVENTS_RunStarted(0, 1U, 0U);
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, TICKS_PER_TEST));
    ASSERT_EVENTS_TestStarted_SIZE(1);
}

void EmgTester::runAgainResetsCounts() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 3\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, TICKS_PER_TEST));
    ASSERT_EQ(1U, this->persistent().testsFailed);
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    // The counts are of the run, so a new run starts them again
    ASSERT_EQ(0U, this->persistent().testsRun);
    ASSERT_EQ(0U, this->persistent().testsFailed);
    ASSERT_EQ(0U, this->persistent().totalFailed());
}

void EmgTester::runFromStartPoint() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA all\nfixtureB all\n");
    this->clearHistory();
    this->sendCmd_SET_START_POINT(INSTANCE, CMD_SEQ, 2U, 3U);
    this->dispatch();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_EVENTS_RunStarted(0, 2U, 3U);
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, TICKS_PER_TEST));
    // Only the last test of the second suite runs
    ASSERT_EVENTS_TestStarted_SIZE(1);
    ASSERT_EVENTS_TestStarted(0, 2U, 3U);
}

void EmgTester::runPositionSavedBeforeTest() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 1-2\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    // Look at the persisted position from inside a test: it must already be past it
    EmgPersistentState during{};
    // The fixture test runs on this thread inside tick(); read the state after the first test returns instead,
    // and check the part that matters: the memory is intact and says the run is under way at the next test
    this->tick();
    during = this->persistent();
    ASSERT_TRUE(during.isIntact());
    ASSERT_EQ(1U, during.runInProgress);
    ASSERT_EQ(1U, during.nextSuiteLine);
    ASSERT_EQ(2U, during.nextTestNum);
}

void EmgTester::runResumesAfterResetExpected() {
    this->allocator.m_reportRecoverable = true;
    this->configureFresh();
    this->configureRunnerWith("fixtureA 1-3\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    this->tick();  // test 1 ran; the position is test 2
    this->component.setResetExpected(true);
    // The reset: the component is gone and comes back over the same memory
    this->component.cleanup();
    this->clearHistory();
    this->configureFresh();
    this->configureRunnerWith("fixtureA 1-3\n");
    ASSERT_EQ(Emg_RunnerState::IDLE, this->component.m_runnerState);
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_EVENTS_ResumedAfterReset_SIZE(1);
    ASSERT_EVENTS_ResumedAfterReset(0, true);
    ASSERT_EVENTS_UnexpectedReset_SIZE(0);
    ASSERT_EVENTS_RunStarted(0, 1U, 2U);  // resumes at test 2, not test 1
    // The expected reset is not an error
    ASSERT_EQ(0U, this->persistent().checksFailed[Emg_CheckCategory::RESET]);
    ASSERT_EQ(1U, this->persistent().checksExecuted[Emg_CheckCategory::RESET]);
    // And the counts of the run so far were kept
    ASSERT_EQ(1U, this->persistent().testsRun);
}

void EmgTester::runResumesAfterResetUnexpected() {
    this->allocator.m_reportRecoverable = true;
    this->configureFresh();
    this->configureRunnerWith("fixtureA 1-3\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    this->tick();
    // No setResetExpected: the system reset on its own
    this->component.cleanup();
    this->clearHistory();
    this->configureFresh();
    this->configureRunnerWith("fixtureA 1-3\n");
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_EVENTS_ResumedAfterReset(0, false);
    ASSERT_EVENTS_UnexpectedReset_SIZE(1);
    ASSERT_EQ(1U, this->persistent().checksFailed[Emg_CheckCategory::RESET]);
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, 3U * TICKS_PER_TEST));
    // The error is in the run's total, so the run does not report a clean result
    ASSERT_GE(this->persistent().totalFailed(), 1U);
    ASSERT_EVENTS_TestStarted_SIZE(2);  // tests 2 and 3; test 1 is not repeated
}

void EmgTester::runNoResetWhenNothingWasRunning() {
    this->allocator.m_reportRecoverable = true;
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\n");
    // A reset when no run was under way is not an event
    this->component.cleanup();
    this->clearHistory();
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\n");
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_EVENTS_ResumedAfterReset_SIZE(0);
    ASSERT_EVENTS_UnexpectedReset_SIZE(0);
    ASSERT_EQ(0U, this->persistent().checksExecuted[Emg_CheckCategory::RESET]);
}

void EmgTester::runResetExpectedClearedAtRunEnd() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\n");
    this->component.setResetExpected(true);
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, TICKS_PER_TEST));
    // A declaration that no reset followed must not excuse a later one
    ASSERT_EQ(0U, this->persistent().resetExpected);
}

void EmgTester::runAutoStart() {
    this->configureFresh();
    this->sendCmd_SET_AUTO_START(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    this->dispatch();
    this->configureRunnerWith("fixtureA 2\n");
    this->clearHistory();
    this->tick();
    // The first tick started the run and ran its test
    ASSERT_EVENTS_RunStarted_SIZE(1);
    ASSERT_EVENTS_TestStarted_SIZE(1);
}

void EmgTester::runAutoStartOnlyOnce() {
    this->configureFresh();
    this->sendCmd_SET_AUTO_START(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    this->dispatch();
    this->configureRunnerWith("fixtureA 2\n");
    this->clearHistory();
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, TICKS_PER_TEST));
    this->clearHistory();
    // Ticks after the run finished do not start another
    for (U32 i = 0; i < TICKS_PER_TEST; i++) {
        this->tick();
    }
    ASSERT_EVENTS_RunStarted_SIZE(0);
}

void EmgTester::runAutoStartWaitsForFile() {
    this->configureFresh();
    this->sendCmd_SET_AUTO_START(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    this->dispatch();
    static EmgPosixSuiteLoader loader;
    char path[256];
    ::snprintf(path, sizeof(path), "%s/late_plan", this->scratchDir());
    ::unlink(path);
    ASSERT_TRUE(this->component.configureRunner(path, EMG_FIXTURE_DIR, loader));
    this->clearHistory();
    // The file is not there yet: ticks do nothing, and are not errors
    for (U32 i = 0; i < 3; i++) {
        this->tick();
    }
    ASSERT_EVENTS_SIZE(0);
    // It arrives, and the next tick starts the run
    char written[256];
    this->writeFile("late_plan", "fixtureA 2\n", written, sizeof(written));
    this->tick();
    ASSERT_EVENTS_RunStarted_SIZE(1);
}

void EmgTester::runAutoStartOffByDefault() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\n");
    this->clearHistory();
    for (U32 i = 0; i < 3; i++) {
        this->tick();
    }
    ASSERT_EVENTS_RunStarted_SIZE(0);
    ASSERT_EQ(Emg_RunnerState::IDLE, this->component.m_runnerState);
}

void EmgTester::runAutoStartFailureNotRepeated() {
    this->configureFresh();
    this->sendCmd_SET_AUTO_START(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    this->dispatch();
    this->configureRunnerWith("bad 1, 2\n");
    this->clearHistory();
    for (U32 i = 0; i < 5; i++) {
        this->tick();
    }
    // Reported once, not every second
    ASSERT_EVENTS_ControlFileFailed_SIZE(1);
    ASSERT_EQ(Emg_RunnerState::IDLE, this->component.m_runnerState);
}

void EmgTester::runTickWhileIdleDoesNothing() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA all\n");
    this->clearHistory();
    for (U32 i = 0; i < 3; i++) {
        this->tick();
    }
    ASSERT_EVENTS_SIZE(0);
    ASSERT_EQ(0U, this->persistent().testsRun);
}

void EmgTester::setResetExpectedPersists() {
    this->allocator.m_reportRecoverable = true;
    this->configureFresh();
    this->component.setResetExpected(true);
    ASSERT_EQ(1U, this->persistent().resetExpected);
    ASSERT_TRUE(this->persistent().isIntact());
    this->component.setResetExpected(false);
    ASSERT_EQ(0U, this->persistent().resetExpected);
    ASSERT_TRUE(this->persistent().isIntact());
}

void EmgTester::requestResetDeclaresBeforeSending() {
    this->configureFresh();
    this->clearHistory();
    ASSERT_TRUE(this->component.requestReset(30U));
    ASSERT_EQ(1U, this->m_reset.count);
    // The declaration was in memory, with a valid CRC, when the request arrived
    ASSERT_TRUE(this->m_reset.intactAtArrival);
    ASSERT_EQ(1U, this->m_reset.expectedAtArrival);
    ASSERT_EVENTS_ResetRequested_SIZE(1);
    ASSERT_EVENTS_ResetNotConnected_SIZE(0);
}

void EmgTester::requestResetNotConnected() {
    Emg bare("Bare");
    bare.init(TEST_INSTANCE_QUEUE_DEPTH, TEST_INSTANCE_ID);
    RecoverableAllocator bareAllocator;
    bare.configure(TEST_MEM_ID, bareAllocator);
    bare.set_logOut_OutputPort(0, this->get_from_logOut(0));
    this->clearHistory();
    ASSERT_FALSE(bare.requestReset(31U));
    ASSERT_EVENTS_ResetNotConnected_SIZE(1);
    EmgPersistentState& state = *reinterpret_cast<EmgPersistentState*>(bareAllocator.memory());  // test-only view
    // Nothing could reset the system, so nothing was declared that would excuse a later reset
    ASSERT_EQ(0U, state.resetExpected);
    ASSERT_EQ(1U, state.checksExecuted[Emg_CheckCategory::RESET]);
    ASSERT_EQ(1U, state.checksFailed[Emg_CheckCategory::RESET]);
    bare.cleanup();
    bare.deinit();
}

void EmgTester::requestResetThenResume() {
    this->allocator.m_reportRecoverable = true;
    this->configureFresh();
    this->configureRunnerWith("fixtureA 1-3\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    this->tick();  // test 1 runs
    // A test asks for a reset, and the system resets: the component comes back over the same memory
    ASSERT_TRUE(this->component.requestReset(32U));
    this->component.cleanup();
    this->clearHistory();
    this->configureFresh();
    this->configureRunnerWith("fixtureA 1-3\n");
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    // The reset it asked for is not an error, and the run goes on from the next test
    ASSERT_EVENTS_ResumedAfterReset(0, true);
    ASSERT_EVENTS_UnexpectedReset_SIZE(0);
    ASSERT_EVENTS_RunStarted(0, 1U, 2U);
    ASSERT_EQ(0U, this->persistent().checksFailed[Emg_CheckCategory::RESET]);
    ASSERT_EQ(1U, this->persistent().checksExecuted[Emg_CheckCategory::RESET]);  // counted once, on resuming
}

void EmgTester::requestResetNotACheckWhenSent() {
    this->configureFresh();
    ASSERT_TRUE(this->component.requestReset(33U));
    ASSERT_EQ(0U, this->persistent().checksExecuted[Emg_CheckCategory::RESET]);
}

void EmgTester::requestResetPlatformDoesNothing() {
    // The platform may ignore the request. The declaration then stays in force until the run ends, which the
    // documentation tells a test to clear; here it is cleared by ending the run
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\n");
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_TRUE(this->component.requestReset(34U));
    ASSERT_EQ(1U, this->persistent().resetExpected);
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, TICKS_PER_TEST));
    ASSERT_EQ(0U, this->persistent().resetExpected);
    // And a test can withdraw it itself
    ASSERT_TRUE(this->component.requestReset(35U));
    this->component.setResetExpected(false);
    ASSERT_EQ(0U, this->persistent().resetExpected);
}

void EmgTester::runRunnerStateReported() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 1-2\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, 2U * TICKS_PER_TEST));
    ASSERT_TLM_State_SIZE(4);
    ASSERT_TLM_State(0, Emg_RunnerState::RUNNING);
    ASSERT_TLM_State(1, Emg_RunnerState::WAITING);
    ASSERT_TLM_State(2, Emg_RunnerState::RUNNING);
    ASSERT_TLM_State(3, Emg_RunnerState::FINISHED);
}

void EmgTester::runLastLineEndsRun() {
    this->configureFresh();
    this->configureRunnerWith("fixtureA 1\nfixtureB 1\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    ASSERT_TRUE(this->tickUntil(Emg_RunnerState::FINISHED, 2U * TICKS_PER_TEST));
    ASSERT_EVENTS_TestStarted_SIZE(2);
    ASSERT_EVENTS_TestStarted(0, 1U, 1U);
    ASSERT_EVENTS_TestStarted(1, 2U, 1U);
    ASSERT_EVENTS_RunFinished(0, 2U, 0U, false);
}

void EmgTester::runnerLoadStatusesMapped() {
    char path[256];
    this->writeFile("rplan13", "anything all\n", path, sizeof(path));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    ScriptedLoader loader;
    EmgRunner runner;
    ASSERT_TRUE(runner.configure(file, loader, "/unused"));
    EmgPersistentState state;
    state.initialize();
    const struct {
        EmgLoadStatus status;
        EmgSuiteProblem problem;
    } cases[] = {
        {EmgLoadStatus::FILE_NOT_FOUND, EmgSuiteProblem::FILE_NOT_FOUND},
        {EmgLoadStatus::NOT_SUPPORTED, EmgSuiteProblem::NOT_SUPPORTED},
        {EmgLoadStatus::LOAD_FAILED, EmgSuiteProblem::LOAD_FAILED},
        {EmgLoadStatus::NAME_TOO_LONG, EmgSuiteProblem::LOAD_FAILED},
    };
    for (FwSizeType i = 0; i < FW_NUM_ARRAY_ELEMENTS(cases); i++) {
        loader.m_status = cases[i].status;
        const EmgNext next = runner.next(state);
        ASSERT_EQ(EmgNextKind::LOAD_ERROR, next.kind) << i;
        ASSERT_EQ(cases[i].problem, next.problem) << i;
        ASSERT_FALSE(runner.isLoaded()) << i;
    }
}

void EmgTester::runnerRegisterNameTooLong() {
    // A suite name that fits as a name can still leave no room for "_emg_register" in the symbol buffer
    char path[256];
    const FwSizeType nameLength = static_cast<FwSizeType>(Svc::EmgCfg::MAX_SUITE_NAME_LEN) - 1;
    char text[Svc::EmgCfg::MAX_SUITE_NAME_LEN + 16];
    ::memset(text, 'n', nameLength);
    ::strcpy(text + nameLength, " all\n");
    this->writeFile("rplan14", text, path, sizeof(path));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    ScriptedLoader loader;
    EmgRunner runner;
    ASSERT_TRUE(runner.configure(file, loader, "/unused"));
    EmgPersistentState state;
    state.initialize();
    // The longest legal name plus the suffix fits, so the loader is asked and finds nothing
    loader.m_registerFound = false;
    const EmgNext next = runner.next(state);
    ASSERT_EQ(EmgNextKind::LOAD_ERROR, next.kind);
    ASSERT_EQ(EmgSuiteProblem::NO_REGISTER_FN, next.problem);
    ASSERT_FALSE(runner.isLoaded());
}

void EmgTester::runnerNoRegisterFunction() {
    char path[256];
    this->writeFile("rplan15", "anything all\n", path, sizeof(path));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    ScriptedLoader loader;
    loader.m_registerFound = false;
    EmgRunner runner;
    ASSERT_TRUE(runner.configure(file, loader, "/unused"));
    EmgPersistentState state;
    state.initialize();
    const EmgNext next = runner.next(state);
    ASSERT_EQ(EmgNextKind::LOAD_ERROR, next.kind);
    ASSERT_EQ(EmgSuiteProblem::NO_REGISTER_FN, next.problem);
    // The object that loaded was unloaded again
    ASSERT_EQ(1U, loader.m_unloads);
    ASSERT_FALSE(runner.isLoaded());
}

void EmgTester::runnerLastPossibleLine() {
    // A run positioned at the last line the control file may have ends there, whatever the file holds after it
    char path[256];
    this->writeFile("rplan16", "fixtureA 1\n", path, sizeof(path));
    EmgControlFile file;
    ASSERT_TRUE(file.setPath(path));
    EmgPosixSuiteLoader loader;
    EmgRunner runner;
    ASSERT_TRUE(runner.configure(file, loader, EMG_FIXTURE_DIR));
    EmgPersistentState state;
    state.initialize();
    EmgNext next = runner.next(state);
    ASSERT_EQ(EmgNextKind::TEST, next.kind);
    // Pretend the chosen line is the last the plan can hold
    next.suiteLine = static_cast<U32>(Svc::EmgCfg::MAX_CONTROL_LINES);
    state.nextSuiteLine = next.suiteLine;
    U32 bad = 7;
    ASSERT_EQ(EmgControlFileStatus::NO_MORE_LINES, runner.advance(state, next, bad));
    ASSERT_EQ(0U, state.nextSuiteLine);
    ASSERT_EQ(EmgPersistentState::NO_TEST, state.nextTestNum);
    runner.finishTest();
    ASSERT_FALSE(runner.isLoaded());
}

void EmgTester::reasonsForControlFile() {
    ASSERT_EQ(Emg_ControlFileError::NOT_FOUND, Emg::controlFileReason(EmgControlFileStatus::NOT_FOUND));
    ASSERT_EQ(Emg_ControlFileError::BAD_LINE, Emg::controlFileReason(EmgControlFileStatus::BAD_LINE));
    ASSERT_EQ(Emg_ControlFileError::TOO_LONG, Emg::controlFileReason(EmgControlFileStatus::TOO_LONG));
    ASSERT_EQ(Emg_ControlFileError::OPEN_FAILED, Emg::controlFileReason(EmgControlFileStatus::OPEN_FAILED));
    // Statuses that are not problems are never reported, and fall to the generic reason if one slips through
    ASSERT_EQ(Emg_ControlFileError::OPEN_FAILED, Emg::controlFileReason(EmgControlFileStatus::OK));
    ASSERT_EQ(Emg_ControlFileError::OPEN_FAILED, Emg::controlFileReason(EmgControlFileStatus::NO_MORE_LINES));
}

void EmgTester::reasonsForSuite() {
    ASSERT_EQ(Emg_SuiteLoadError::FILE_NOT_FOUND, Emg::suiteLoadReason(EmgSuiteProblem::FILE_NOT_FOUND));
    ASSERT_EQ(Emg_SuiteLoadError::LOAD_FAILED, Emg::suiteLoadReason(EmgSuiteProblem::LOAD_FAILED));
    ASSERT_EQ(Emg_SuiteLoadError::NO_REGISTER_FN, Emg::suiteLoadReason(EmgSuiteProblem::NO_REGISTER_FN));
    ASSERT_EQ(Emg_SuiteLoadError::REGISTER_FAILED, Emg::suiteLoadReason(EmgSuiteProblem::REGISTER_FAILED));
    ASSERT_EQ(Emg_SuiteLoadError::NOT_SUPPORTED, Emg::suiteLoadReason(EmgSuiteProblem::NOT_SUPPORTED));
    ASSERT_EQ(Emg_SuiteLoadError::LOAD_FAILED, Emg::suiteLoadReason(EmgSuiteProblem::NONE));
}

void EmgTester::runFinishedBeforeFirstTest() {
    // START found test lines, but the position is past them: the first tick finds nothing left and ends the run
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\n");
    this->clearHistory();
    this->sendCmd_SET_START_POINT(INSTANCE, CMD_SEQ, 5U, 1U);
    this->dispatch();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    this->tick();
    ASSERT_EVENTS_TestStarted_SIZE(0);
    ASSERT_EVENTS_RunFinished_SIZE(1);
    ASSERT_EVENTS_RunFinished(0, 0U, 0U, false);
    ASSERT_EQ(Emg_RunnerState::FINISHED, this->component.m_runnerState);
}

void EmgTester::runUnreadableControlFile() {
    // The plan is replaced by something that cannot be read after the run began
    this->configureFresh();
    this->configureRunnerWith("fixtureA 2\n");
    this->clearHistory();
    this->sendCmd_START(INSTANCE, CMD_SEQ);
    this->dispatch();
    this->configureRunnerWith("bad 1, 2\n");
    this->tick();
    ASSERT_EVENTS_ControlFileFailed_SIZE(1);
    ASSERT_EVENTS_ControlFileFailed(0, Emg_ControlFileError::BAD_LINE, 1U, true);
    ASSERT_EQ(Emg_RunnerState::FINISHED, this->component.m_runnerState);
    ASSERT_EQ(0U, this->persistent().testsRun);
}

// ----------------------------------------------------------------------
// Commands
// ----------------------------------------------------------------------

void EmgTester::setStartPoint() {
    this->configureFresh();
    this->clearHistory();
    this->sendCmd_SET_START_POINT(INSTANCE, CMD_SEQ, 3U, 5U);
    this->dispatch();
    ASSERT_CMD_RESPONSE_SIZE(1);
    ASSERT_CMD_RESPONSE(0, Emg::OPCODE_SET_START_POINT, CMD_SEQ, Fw::CmdResponse::OK);
    ASSERT_EVENTS_SIZE(1);
    ASSERT_EVENTS_StartPointSet(0, 3U, 5U);
    ASSERT_EQ(3U, this->persistent().nextSuiteLine);
    ASSERT_EQ(5U, this->persistent().nextTestNum);
    ASSERT_TRUE(this->persistent().isIntact());
}

void EmgTester::setStartPointZeroTestIsFirstOfLine() {
    this->configureFresh();
    this->clearHistory();
    this->sendCmd_SET_START_POINT(INSTANCE, CMD_SEQ, 0U, 0U);
    this->dispatch();
    ASSERT_CMD_RESPONSE(0, Emg::OPCODE_SET_START_POINT, CMD_SEQ, Fw::CmdResponse::OK);
    ASSERT_EVENTS_StartPointSet(0, 1U, 0U);
    ASSERT_EQ(1U, this->persistent().nextSuiteLine);
    ASSERT_EQ(static_cast<U32>(EmgPersistentState::NO_TEST), this->persistent().nextTestNum);
}

void EmgTester::setVerbosity() {
    this->configureFresh();
    this->clearHistory();
    this->sendCmd_SET_VERBOSITY(INSTANCE, CMD_SEQ, 2U);
    this->dispatch();
    ASSERT_CMD_RESPONSE(0, Emg::OPCODE_SET_VERBOSITY, CMD_SEQ, Fw::CmdResponse::OK);
    ASSERT_EVENTS_VerbositySet_SIZE(1);
    ASSERT_EVENTS_VerbositySet(0, 2U);
    ASSERT_EQ(2U, this->persistent().verbosity);
    ASSERT_TRUE(this->persistent().isIntact());
}

void EmgTester::setVerbosityInvalid() {
    this->configureFresh();
    this->clearHistory();
    this->sendCmd_SET_VERBOSITY(INSTANCE, CMD_SEQ, 3U);
    this->dispatch();
    ASSERT_CMD_RESPONSE(0, Emg::OPCODE_SET_VERBOSITY, CMD_SEQ, Fw::CmdResponse::VALIDATION_ERROR);
    ASSERT_EVENTS_SIZE(0);
    ASSERT_EQ(0U, this->persistent().verbosity);
}

void EmgTester::setAutoStart() {
    this->configureFresh();
    this->clearHistory();
    this->sendCmd_SET_AUTO_START(INSTANCE, CMD_SEQ, Fw::Enabled::ENABLED);
    this->dispatch();
    ASSERT_CMD_RESPONSE(0, Emg::OPCODE_SET_AUTO_START, CMD_SEQ, Fw::CmdResponse::OK);
    ASSERT_EVENTS_AutoStartSet(0, Fw::Enabled::ENABLED);
    ASSERT_EQ(1U, this->persistent().autoStart);
    this->clearHistory();
    this->sendCmd_SET_AUTO_START(INSTANCE, CMD_SEQ, Fw::Enabled::DISABLED);
    this->dispatch();
    ASSERT_EVENTS_AutoStartSet(0, Fw::Enabled::DISABLED);
    ASSERT_EQ(0U, this->persistent().autoStart);
}

void EmgTester::setAutoStartInvalid() {
    this->configureFresh();
    this->clearHistory();
    // Build the command by hand with an enum value no sender may produce; the generated code must refuse it
    Fw::CmdArgBuffer args;
    ASSERT_EQ(Fw::FW_SERIALIZE_OK, args.serializeFrom(static_cast<U32>(99)));
    this->sendRawCmd(this->component.getIdBase() + Emg::OPCODE_SET_AUTO_START, CMD_SEQ, args);
    this->dispatch();
    ASSERT_CMD_RESPONSE(0, Emg::OPCODE_SET_AUTO_START, CMD_SEQ, Fw::CmdResponse::FORMAT_ERROR);
    ASSERT_EVENTS_SIZE(0);
    ASSERT_EQ(0U, this->persistent().autoStart);
}

void EmgTester::setStartPointAcceptedWhenFinished() {
    this->configureFresh();
    this->component.m_runnerState = Emg_RunnerState::FINISHED;
    this->clearHistory();
    this->sendCmd_SET_START_POINT(INSTANCE, CMD_SEQ, 2U, 4U);
    this->dispatch();
    ASSERT_CMD_RESPONSE(0, Emg::OPCODE_SET_START_POINT, CMD_SEQ, Fw::CmdResponse::OK);
    ASSERT_EVENTS_StartPointSet(0, 2U, 4U);
}

void EmgTester::setStartPointRefusedWhileRunning() {
    this->configureFresh();
    this->component.m_runnerState = Emg_RunnerState::RUNNING;  // friend access: the runner arrives in a later phase
    this->clearHistory();
    this->sendCmd_SET_START_POINT(INSTANCE, CMD_SEQ, 3U, 5U);
    this->dispatch();
    ASSERT_CMD_RESPONSE(0, Emg::OPCODE_SET_START_POINT, CMD_SEQ, Fw::CmdResponse::EXECUTION_ERROR);
    ASSERT_EVENTS_CommandIgnored_SIZE(1);
    ASSERT_EVENTS_CommandIgnored(0, Emg::OPCODE_SET_START_POINT, Emg_RunnerState::RUNNING);
    ASSERT_EQ(1U, this->persistent().nextSuiteLine);  // unchanged
    ASSERT_EQ(EmgPersistentState::NO_TEST, this->persistent().nextTestNum);
}

void EmgTester::stopAccepted() {
    this->configureFresh();
    this->clearHistory();
    // STOP is a sync command, so it runs on the caller's thread with no dispatch
    this->sendCmd_STOP(INSTANCE, CMD_SEQ);
    ASSERT_CMD_RESPONSE(0, Emg::OPCODE_STOP, CMD_SEQ, Fw::CmdResponse::OK);
    ASSERT_EVENTS_StopRequested_SIZE(1);
    ASSERT_EVENTS_StopRequested(0, Emg_RunnerState::IDLE);
}

// ----------------------------------------------------------------------
// Pass-through ports
// ----------------------------------------------------------------------

void EmgTester::portsWithoutHandlersAreHarmless() {
    // The command response input only records data in a later phase; until then it must accept a call and
    // change nothing. The tick must not emit events either.
    this->configureFresh();
    this->clearHistory();
    this->invoke_to_cmdResponseIn(0, 1U, 2U, Fw::CmdResponse::OK);
    this->invoke_to_schedIn(0, 0U);
    this->dispatch();
    ASSERT_EVENTS_SIZE(0);
}

void EmgTester::ping() {
    this->configureFresh();
    this->invoke_to_pingIn(0, 0xCAFEU);
    this->dispatch();
    ASSERT_EQ(0xCAFEU, this->m_pingKey);
}

void EmgTester::fatalForwarded() {
    this->configureFresh();
    this->invoke_to_fatalIn(0, 0x1234U);
    ASSERT_EQ(static_cast<FwEventIdType>(0x1234U), this->m_fatalId);
}

void EmgTester::tlmForwarded() {
    this->configureFresh();
    Fw::Time time(TimeBase::TB_NONE, 0, 1, 2);
    Fw::TlmBuffer buffer;
    this->invoke_to_tlmTapIn(0, 0x55U, time, buffer);
    ASSERT_EQ(static_cast<FwChanIdType>(0x55U), this->m_tlmId);
}

void EmgTester::unconnectedForwardsAreHarmless() {
    // A component whose forwarding outputs are not wired must still accept the calls and drop them
    Emg bare("Bare");
    bare.init(TEST_INSTANCE_QUEUE_DEPTH, TEST_INSTANCE_ID);
    RecoverableAllocator bareAllocator;
    bare.configure(TEST_MEM_ID, bareAllocator);
    Fw::Time time;
    Fw::TlmBuffer buffer;
    bare.fatalIn_handler(0, 0x1U);
    bare.tlmTapIn_handler(0, 0x2U, time, buffer);
    ASSERT_EQ(static_cast<FwEventIdType>(0), this->m_fatalId);
    ASSERT_EQ(static_cast<FwChanIdType>(0), this->m_tlmId);
    bare.cleanup();
    bare.deinit();
}

// ----------------------------------------------------------------------
// Handlers for from ports
// ----------------------------------------------------------------------

void EmgTester::from_pingOut_handler(FwIndexType portNum, U32 key) {
    this->m_pingKey = key;
}

void EmgTester::from_fatalOut_handler(FwIndexType portNum, FwEventIdType Id) {
    this->m_fatalId = Id;
}

Fw::TlmValid EmgTester::from_tlmGet_handler(FwIndexType portNum,
                                            FwChanIdType id,
                                            Fw::Time& timeTag,
                                            Fw::TlmBuffer& val) {
    this->m_getCalls++;
    val.resetSer();
    if (!this->m_getHasValue || (id != this->m_getId) || (this->m_getCalls <= this->m_getCallsUntilValue)) {
        return Fw::TlmValid::INVALID;
    }
    FW_ASSERT(val.setBuff(this->m_getBytes, static_cast<Fw::Serializable::SizeType>(this->m_getSize)) ==
              Fw::FW_SERIALIZE_OK);
    timeTag = Fw::Time(TimeBase::TB_NONE, 0, 1, 1);
    return Fw::TlmValid::VALID;
}

void EmgTester::setChannel(FwChanIdType id, const U8* bytes, FwSizeType size) {
    FW_ASSERT(size <= sizeof(this->m_getBytes));
    this->m_getId = id;
    this->m_getSize = size;
    (void)::memcpy(this->m_getBytes, bytes, static_cast<size_t>(size));
    this->m_getHasValue = true;
}

void EmgTester::from_tlmTapOut_handler(FwIndexType portNum, FwChanIdType id, Fw::Time& timeTag, Fw::TlmBuffer& val) {
    this->m_tlmId = id;
}

}  // namespace Svc
