// ======================================================================
// \title  Emg.hpp
// \brief  Onboard integration-test harness component
// ======================================================================

#ifndef Svc_Emg_HPP
#define Svc_Emg_HPP

#include <Fw/Cmd/CmdArgBuffer.hpp>
#include <Fw/Com/ComBuffer.hpp>
#include <Fw/Com/ComPacket.hpp>
#include <Fw/Log/LogBuffer.hpp>
#include <Fw/Types/Assert.hpp>
#include <Fw/Types/MemAllocator.hpp>
#include <atomic>
#include <Svc/Emg/EmgCmdTracker.hpp>
#include <Svc/Emg/EmgComponentAc.hpp>
#include <Svc/Emg/EmgControlFile.hpp>
#include <Svc/Emg/EmgDataProduct.hpp>
#include <Svc/Emg/EmgEventHistory.hpp>
#include <Svc/Emg/EmgLog.hpp>
#include <Svc/Emg/EmgFatalLog.hpp>
#include <Svc/Emg/EmgPersistentState.hpp>
#include <Svc/Emg/EmgRunner.hpp>
#include <Svc/Emg/EmgSuiteLoader.hpp>
#include <Svc/Emg/EmgTlmHistory.hpp>
#include <Svc/Emg/EmgTlmMatch.hpp>
#include <Svc/Emg/EmgWait.hpp>

// ----------------------------------------------------------------------
// Macros for tests
//
// Each expands to one call of an Emg member with __LINE__ filled in. They are macros only for the line number,
// and name Emg members, which are resolved where the macro is used, so they can come before the class.
// ----------------------------------------------------------------------

//! Checks that capture the source line, so a failure reports where it was
//!
//! EMG_EXPECT_TRUE(emg, x) is emg.expectTrue(x, __LINE__), and the others follow. They are macros only for the line
//! number; each expands to one ordinary call.
#define EMG_EXPECT_TRUE(emg, condition) ((emg).expectTrue((condition), static_cast<U32>(__LINE__)))
#define EMG_EXPECT_FALSE(emg, condition) ((emg).expectFalse((condition), static_cast<U32>(__LINE__)))
#define EMG_VERIFY_EVENT(emg, id, timeoutMs) \
    ((emg).verifyEvent((id), nullptr, 0, (timeoutMs), static_cast<U32>(__LINE__)))
#define EMG_VERIFY_EVENT_ARGS(emg, id, timeoutMs, ...) \
    ((emg).verifyEventArgs((id), (timeoutMs), static_cast<U32>(__LINE__), __VA_ARGS__))
#define EMG_VERIFY_EVENT_ABSENT(emg, id, timeoutMs) \
    ((emg).verifyEventAbsent((id), (timeoutMs), static_cast<U32>(__LINE__)))
#define EMG_VERIFY_TLM(emg, type, id, value, timeoutMs) \
    ((emg).template verifyTlm<type>((id), (value), (timeoutMs), static_cast<U32>(__LINE__)))
#define EMG_VERIFY_DP_EXISTS(emg, id, notBefore, timeoutMs) \
    ((emg).verifyDpExists((id), (notBefore), (timeoutMs), static_cast<U32>(__LINE__)))
#define EMG_VERIFY_DP_ABSENT(emg, id, notBefore, timeoutMs) \
    ((emg).verifyDpAbsent((id), (notBefore), (timeoutMs), static_cast<U32>(__LINE__)))
#define EMG_DP_EXPECT(emg, type, value) ((emg).template dpExpect<type>((value), static_cast<U32>(__LINE__)))
#define EMG_DP_END(emg) ((emg).dpEnd(static_cast<U32>(__LINE__)))
// The line comes first, in sendCmdAt, so the command's arguments can be left out without a trailing comma. A comma
// before an empty __VA_ARGS__ is not valid C++14, and ##__VA_ARGS__ is a GNU extension that -pedantic rejects.
#define EMG_SEND_CMD(emg, ...) ((emg).sendCmdAt(static_cast<U32>(__LINE__), __VA_ARGS__))

namespace Svc {

class Emg final : public EmgComponentBase {
    friend class EmgTester;

  public:
    // ----------------------------------------------------------------------
    // Construction, initialization, and destruction
    // ----------------------------------------------------------------------

    //! Construct Emg object
    explicit Emg(const char* const compName  //!< The component name
    );

    //! Destroy Emg object
    ~Emg();

    //! Allocate and, if valid, resume the persistent state
    //!
    //! The state is resumed only if the allocator reports the memory recoverable and its magic, version, CRC
    //! and field ranges are valid. Otherwise it is initialized and PersistentStateInitialized is emitted.
    //! Call once, after init() and before the component is used.
    void configure(FwEnumStoreType memId,       //!< Identifier used when dealing with the Fw::MemAllocator
                   Fw::MemAllocator& allocator  //!< Allocator for the persistent state. MUST outlive the component
    );

    //! Tell the runner where the plan and the suites are, and how to load a suite
    //!
    //! Call after configure(). Until it is called START refuses to run. The loader must outlive the component.
    //! \return false, leaving the runner unconfigured, if a path does not fit
    bool configureRunner(const char* controlFilePath,  //!< path of the test control file
                         const char* suiteDirectory,   //!< directory suites are loaded from
                         EmgSuiteLoader& loader        //!< how suites are loaded
    );

    //! Tell EMG where data products are written, for the data product checks
    //!
    //! Optional: without it, every data product check fails with NOT_CONFIGURED. Call after configure().
    //! \return false, leaving it unset, if the path does not fit
    bool configureDataProducts(const char* directory  //!< directory the data products are written to
    );

    //! Tell EMG where to write run logs, which SET_LOG_ENABLED turns on
    //!
    //! Optional: with logging enabled and no directory, each run reports LogFileFailed and goes on without a log.
    //! Call after configure(). The directory is created when a run starts.
    //! \return false, leaving it unset, if the path does not fit
    bool configureLog(const char* directory  //!< directory the run logs are written to
    );

    //! Add a line to the run log, when logging is on
    //!
    //! For a suite that wants a note in the log. The text is written as it is, up to the line limit, and is never
    //! used as a format string. It is kept at every verbosity level.
    void logLine(const char* text);

    //! Free the persistent state; call once before destruction
    void cleanup();

    //! Declare that the test now running expects the system to reset, so the reset is not counted as an error
    //!
    //! Persisted before returning, so it survives the reset it announces.
    void setResetExpected(bool expected);

    //! Ask the platform to reset the system, having declared that the reset is expected
    //!
    //! The declaration is saved to memory before the request goes out, because the request may reset the system
    //! before this call returns. If the platform does not reset, the call returns and the declaration stays in
    //! force until the run ends, so the test should call setResetExpected(false) if it carries on.
    //!
    //! If resetRequest is not connected nothing can reset the system, so no declaration is made, the check fails,
    //! and ResetNotConnected is reported.
    //! \return true if the request was sent
    bool requestReset(U32 line  //!< source line of the call, for CheckFailed
    );

    // ----------------------------------------------------------------------
    // Test API: data products
    //
    // A test finds a product, then steps through its records in order, as the earlier verify calls did. The product is
    // read from the file a chunk at a time and is never held whole in memory. Its data hash is checked when the last
    // byte has been read, which dpEnd() does for what is left. A check that fails closes the product, so the checks
    // after it fail too and a test is not misled by values read from the wrong place.
    // ----------------------------------------------------------------------

    //! The time to use as notBefore for a product the test is about to cause: the component's time now
    Fw::Time dpNow();

    //! Wait up to timeoutMs for a product with this id, written at or after notBefore, and open it
    //!
    //! Opens the newest such product and checks its header. A failure is counted in the DATA_PRODUCT category.
    //! \return true if a product was found and its header is valid
    bool verifyDpExists(FwDpIdType id, const Fw::Time& notBefore, U32 timeoutMs, U32 line);

    //! Check that no product with this id was written at or after notBefore, over timeoutMs
    //! \return true if none appeared
    bool verifyDpAbsent(FwDpIdType id, const Fw::Time& notBefore, U32 timeoutMs, U32 line);

    //! Check the priority in the header of the open product
    bool dpExpectPriority(U32 expected, U32 line);

    //! Check the time tag in the header of the open product
    bool dpExpectTime(const Fw::Time& expected, U32 line);

    //! Check the size of the data the header states
    bool dpExpectDataSize(FwSizeType expected, U32 line);

    //! Read the next value of the open product and check it equals expected
    //!
    //! The value is read as T in big-endian order. For floating-point types, dpExpectNear compares within a tolerance.
    template <typename T>
    bool dpExpect(T expected, U32 line) {
        T actual = T();
        const EmgDpStatus status = this->dpRead<T>(actual);
        return this->dpResult(status, status == EmgDpStatus::OK && actual == expected, line);
    }

    //! As dpExpect, for F32 or F64, within a tolerance
    template <typename T>
    bool dpExpectNear(T expected, T tolerance, U32 line) {
        T actual = T();
        const EmgDpStatus status = this->dpRead<T>(actual);
        const EmgTlmNear<T> near = {expected, tolerance};
        return this->dpResult(status, status == EmgDpStatus::OK && near(actual), line);
    }

    //! Read the next size bytes and check they equal expected
    bool dpExpectBytes(const U8* expected, FwSizeType size, U32 line);

    //! Read a string as F Prime serializes it, its length and then its characters, and check it equals expected
    bool dpExpectString(const char* expected, U32 line);

    //! Pass over size bytes without checking them; they still count toward the hash
    bool dpSkip(FwSizeType size, U32 line);

    //! Check that all of the data has been read or skipped, and that its hash is right, then close the product
    //!
    //! A test that does not call this has not checked the data hash, and reading stops being checked when the test
    //! ends. The product stays open until the next product is found, a check fails, or the run is cleaned up.
    bool dpEnd(U32 line);

    //! Read everything and check only the data hash, then close the product; for a test that wants no values
    bool dpCheckWhole(U32 line);

    //! Close the open product, if any
    void dpClose();

    // ----------------------------------------------------------------------
    // Test API: general checks
    // ----------------------------------------------------------------------

    //! Check a condition the test worked out itself
    //!
    //! A failed check is counted in the EXPECT category and reported with CheckFailed, with an id of 0.
    //! \return the condition, so a test can stop early on a failure
    bool expectTrue(bool condition, U32 line  //!< source line of the check, for CheckFailed
    );

    //! Check that a condition is false; as expectTrue, for the opposite condition
    bool expectFalse(bool condition, U32 line);

    //! Let time pass: block for durationMs, polling nothing
    //!
    //! For a test that needs a channel to move on, or a repeating event to repeat, before it looks. Not a check.
    void wait(U32 durationMs);

    //! End the run after the test that is calling this finishes
    //!
    //! For a test whose setup failed, so the tests after it would only add noise. It does the same as the STOP
    //! command and reports StopRequested. The calling test still runs to its end and is counted as usual.
    void stop();

    //! Add errors the test counted itself, for a failure its own code found
    //!
    //! Counted in the EXTERNAL category, and the test fails if the count is above 0.
    void addErrors(U32 count);

    // ----------------------------------------------------------------------
    // Test API: event verification
    //
    // These block, polling every EmgCfg::POLL_PERIOD_MS, so they must be called only from test code running on
    // EMG's own thread. They never block the rate group.
    // ----------------------------------------------------------------------

    //! Wait up to timeoutMs for an event with the given id whose leading serialized arguments equal expected
    //!
    //! A failed check is counted in the EVENT category and reported with CheckFailed.
    //!
    //! \return true if the event was seen
    bool verifyEvent(FwEventIdType id,
                     const U8* expected,
                     FwSizeType expectedSize,
                     U32 timeoutMs,
                     U32 line  //!< source line of the check, for CheckFailed
    );

    //! Wait for an event whose leading arguments equal the ones given
    //!
    //! The arguments are serialized the way the event's own code serializes them, so pass each as the type the event
    //! declares: a U8 argument must be a U8, not an int. Arguments after the ones given are not compared. A string
    //! argument is its length and then its characters, as Fw::LogStringArg serializes.
    template <typename... Args>
    bool verifyEventArgs(FwEventIdType id, U32 timeoutMs, U32 line, const Args&... args) {
        Fw::LogBuffer buffer;
        const bool packed = this->packEventArgs(buffer, args...);
        return this->verifyEventPacked(id, buffer, packed, timeoutMs, line);
    }

    //! Check that no event with the given id is seen within timeoutMs
    //!
    //! The history is searched first, so an event that arrived before the call counts as seen. Call clearEvents()
    //! before the action under test to check only what it causes.
    //! \return true if none was seen
    bool verifyEventAbsent(FwEventIdType id, U32 timeoutMs, U32 line);

    //! Number of recorded events with the given id
    FwSizeType countEvents(FwEventIdType id) const;

    //! Discard every recorded event
    void clearEvents();

    // ----------------------------------------------------------------------
    // Test API: commanding
    //
    // A test sends one command at a time and waits for the answer, which the command dispatcher returns on
    // cmdResponseIn. Arguments are serialized the way the generated command code deserializes them, so pass each
    // argument as the type the command declares: U8 for a U8, not an int.
    // ----------------------------------------------------------------------

    //! Send a command and wait for its response
    //!
    //! A failed check is counted in the COMMAND category and reported with CheckFailed, and a more specific event
    //! says whether the command was not sent, was not answered in time, or was answered differently.
    //!
    //! \param opcode     opcode of the command, including the component's base id
    //! \param expected   the response the test expects, usually Fw::CmdResponse::OK
    //! \param timeoutMs  how long to wait for the response
    //! \param line       source line of the check, for CheckFailed
    //! \param args       the command's arguments, each serialized in turn; none for a command without any
    //! \return true if the command was sent and answered as expected
    template <typename... Args>
    bool sendCmd(FwOpcodeType opcode, Fw::CmdResponse expected, U32 timeoutMs, U32 line, const Args&... args) {
        Fw::CmdArgBuffer buffer;
        const bool packed = this->packArgs(buffer, args...);
        return this->sendCmdPacked(opcode, expected, timeoutMs, line, buffer, packed);
    }

    //! sendCmd with the line first, which is the form EMG_SEND_CMD expands to
    template <typename... Args>
    bool sendCmdAt(U32 line, FwOpcodeType opcode, Fw::CmdResponse expected, U32 timeoutMs, const Args&... args) {
        return this->sendCmd(opcode, expected, timeoutMs, line, args...);
    }

    // ----------------------------------------------------------------------
    // Test API: telemetry verification
    //
    // Values are read from the telemetry channel store through tlmGet, so they are the latest value of a channel.
    // Telemetry carries no type: a value is accepted as T if its serialized size is exactly sizeof(T), so types of
    // the same size cannot be told apart.
    // ----------------------------------------------------------------------

    //! Wait up to timeoutMs for channel id to equal expected
    //!
    //! A failed check is counted in the TELEMETRY category and reported with CheckFailed.
    //! \return true if the channel took the expected value
    template <typename T>
    bool verifyTlm(FwChanIdType id, T expected, U32 timeoutMs, U32 line) {
        EmgTlmExact<T> match = {expected};
        return this->verifyTlmMatching<T, EmgTlmExact<T>>(id, match, timeoutMs, line);
    }

    //! As verifyTlm, but only the bits selected by mask must match; for integer types
    template <typename T>
    bool verifyTlmMasked(FwChanIdType id, T expected, T mask, U32 timeoutMs, U32 line) {
        EmgTlmMasked<T> match = {expected, mask};
        return this->verifyTlmMatching<T, EmgTlmMasked<T>>(id, match, timeoutMs, line);
    }

    //! As verifyTlm, but the value need only be within tolerance of expected; for F32 and F64
    template <typename T>
    bool verifyTlmNear(FwChanIdType id, T expected, T tolerance, U32 timeoutMs, U32 line) {
        EmgTlmNear<T> match = {expected, tolerance};
        return this->verifyTlmMatching<T, EmgTlmNear<T>>(id, match, timeoutMs, line);
    }

    //! As above with the default tolerance, `EmgCfg::DEFAULT_FLOAT_TOLERANCE`
    template <typename T>
    bool verifyTlmNear(FwChanIdType id, T expected, U32 timeoutMs, U32 line) {
        return this->verifyTlmNear<T>(id, expected, static_cast<T>(Svc::EmgCfg::DEFAULT_FLOAT_TOLERANCE), timeoutMs,
                                      line);
    }

    //! Read the current value of channel id without waiting
    //!
    //! A failure is counted in the TELEMETRY category and reported with CheckFailed.
    //! \return true if the channel has a value of the size of T, which is then stored in value
    template <typename T>
    bool getTlm(FwChanIdType id, T& value, U32 line) {
        const bool ok = this->readTlm<T>(id, value);
        this->recordCheck(Emg_CheckCategory::TELEMETRY, ok, id, line);
        return ok;
    }

    //! Wait up to timeoutMs for the telemetry tap to have seen channel id equal to expected
    //!
    //! This checks that a value was ever sent, which tlmGet cannot: it only holds the latest. Needs the tap wired
    //! through tlmTapIn. A failed check is counted in the TELEMETRY category.
    //! \return true if a sample matching expected was seen
    template <typename T>
    bool verifyTlmSeen(FwChanIdType id, T expected, U32 timeoutMs, U32 line) {
        EmgWait wait(timeoutMs);
        bool seen = this->tlmSampleSeen<T>(id, expected);
        for (U32 poll = 0; (poll < wait.maxPolls()) && !seen && !wait.expired(); poll++) {
            wait.pause();
            seen = this->tlmSampleSeen<T>(id, expected);
        }
        this->recordCheck(Emg_CheckCategory::TELEMETRY, seen, id, line);
        return seen;
    }

    //! Discard every sample the tap has recorded
    void clearTlmSamples();

  private:
    // ----------------------------------------------------------------------
    // Handler implementations for typed input ports
    // ----------------------------------------------------------------------

    void cmdResponseIn_handler(FwIndexType portNum,
                               FwOpcodeType opCode,
                               U32 cmdSeq,
                               const Fw::CmdResponse& response) override;

    void eventPktIn_handler(FwIndexType portNum, Fw::ComBuffer& data, U32 context) override;

    void fatalIn_handler(FwIndexType portNum, FwEventIdType Id) override;

    void pingIn_handler(FwIndexType portNum, U32 key) override;

    void schedIn_handler(FwIndexType portNum, U32 context) override;

    void tlmTapIn_handler(FwIndexType portNum, FwChanIdType id, Fw::Time& timeTag, Fw::TlmBuffer& val) override;

  private:
    // ----------------------------------------------------------------------
    // Handler implementations for commands
    // ----------------------------------------------------------------------

    void START_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) override;

    void STOP_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) override;

    void SET_START_POINT_cmdHandler(FwOpcodeType opCode, U32 cmdSeq, U32 suiteLine, U32 testNum) override;

    void SET_VERBOSITY_cmdHandler(FwOpcodeType opCode, U32 cmdSeq, U8 level) override;

    void SET_AUTO_START_cmdHandler(FwOpcodeType opCode, U32 cmdSeq, const Fw::Enabled& enable) override;

    void SET_LOG_ENABLED_cmdHandler(FwOpcodeType opCode, U32 cmdSeq, const Fw::Enabled& enable) override;

    // Overflow hooks run on the thread that sent the command, not EMG's thread, so they touch no runner state
    void START_cmdOverflowHook(FwOpcodeType opCode, U32 cmdSeq) override;

    void SET_START_POINT_cmdOverflowHook(FwOpcodeType opCode, U32 cmdSeq) override;

    void SET_VERBOSITY_cmdOverflowHook(FwOpcodeType opCode, U32 cmdSeq) override;

    void SET_AUTO_START_cmdOverflowHook(FwOpcodeType opCode, U32 cmdSeq) override;

    void SET_LOG_ENABLED_cmdOverflowHook(FwOpcodeType opCode, U32 cmdSeq) override;

    void commandQueueFull(FwOpcodeType opCode, U32 cmdSeq);

  private:
    // ----------------------------------------------------------------------
    // Helpers
    // ----------------------------------------------------------------------

    //! The persistent state, checked for range at each use
    EmgPersistentState& state();

    //! Count a check and, if it failed, record the failure in persistent state and report it
    void recordCheck(Emg_CheckCategory category, bool passed, FwEventIdType checkedId, U32 line);

    //! Wait until an event with the given id and leading arguments is recorded, or timeoutMs passes, polling at
    //! the configured period
    //! \return true if the event with the given id and arguments was found before the timeout
    bool waitForEvent(FwEventIdType id, const U8* expected, FwSizeType expectedSize, U32 timeoutMs);

    //! Serialize each event argument in turn into buffer; false if one does not fit
    bool packEventArgs(Fw::LogBuffer& buffer) {
        static_cast<void>(buffer);
        return true;
    }

    template <typename First, typename... Rest>
    bool packEventArgs(Fw::LogBuffer& buffer, const First& first, const Rest&... rest) {
        if (buffer.serializeFrom(first) != Fw::FW_SERIALIZE_OK) {
            return false;
        }
        return this->packEventArgs(buffer, rest...);
    }

    //! The non-template half of verifyEventArgs
    bool verifyEventPacked(FwEventIdType id, Fw::LogBuffer& arguments, bool packed, U32 timeoutMs, U32 line);

    //! Serialize each argument in turn into buffer; false if one does not fit
    bool packArgs(Fw::CmdArgBuffer& buffer) {
        static_cast<void>(buffer);
        return true;
    }

    template <typename First, typename... Rest>
    bool packArgs(Fw::CmdArgBuffer& buffer, const First& first, const Rest&... rest) {
        if (buffer.serializeFrom(first) != Fw::FW_SERIALIZE_OK) {
            return false;
        }
        return this->packArgs(buffer, rest...);
    }

    //! Build the command packet, send it, and wait; the non-template half of sendCmd
    bool sendCmdPacked(FwOpcodeType opcode,
                       Fw::CmdResponse expected,
                       U32 timeoutMs,
                       U32 line,
                       Fw::CmdArgBuffer& arguments,
                       bool packed);

    //! Read the next T of the open product; T is one of U8, U16, U32, U64, F32, F64
    template <typename T>
    EmgDpStatus dpRead(T& value);

    //! Count a data product check; on failure report it, and close the product so later checks do not read from the
    //! wrong place
    bool dpResult(EmgDpStatus status, bool passed, U32 line);

    //! Add a line to the run log if logging is on and the verbosity is at least level
    void logWrite(U8 level, const char* text);

    //! Add a line, built from a format and its arguments, to the run log
    //!
    //! Formats are fixed strings in EMG's own code, never text from a suite or from the ground
#if defined(__GNUC__)
    __attribute__((format(printf, 3, 4)))
#endif
    void
    logf(U8 level, const char* format, ...);

    //! Open the run's log if logging is on and a run is under way; reports LogFileFailed if it cannot
    void openLog();

    //! Report a failed data product check as an event and in the log
    void reportDpCheckFailed(U32 productId, Emg_DpProblem problem, U32 offset);

    //! Report a failed data product check with a problem that is not a read status
    bool dpFail(Emg_DpProblem problem, U32 line);

    //! The event reason for a data product status
    static Emg_DpProblem dpProblem(EmgDpStatus status);

    //! Report events saved before the last reset
    void reportSavedFatals();

    //! Read channel id once and decode it as T
    template <typename T>
    bool readTlm(FwChanIdType id, T& value) {
        Fw::TlmBuffer buffer;
        Fw::Time time;
        if (!this->isConnected_tlmGet_OutputPort(0)) {
            return false;
        }
        if (this->tlmGet_out(0, id, time, buffer) != Fw::TlmValid::VALID) {
            return false;
        }
        return emgDecodeTlm<T>(buffer, value);
    }

    //! Poll until the channel matches, or the time is up
    template <typename T, typename Matcher>
    bool verifyTlmMatching(FwChanIdType id, const Matcher& matcher, U32 timeoutMs, U32 line) {
        EmgWait wait(timeoutMs);
        T value = T();
        bool matched = this->readTlm<T>(id, value) && matcher(value);
        for (U32 poll = 0; (poll < wait.maxPolls()) && !matched && !wait.expired(); poll++) {
            wait.pause();
            matched = this->readTlm<T>(id, value) && matcher(value);
        }
        this->recordCheck(Emg_CheckCategory::TELEMETRY, matched, id, line);
        return matched;
    }

    //! True if a tap sample for id decodes as T and equals expected
    template <typename T>
    bool tlmSampleSeen(FwChanIdType id, T expected) const {
        const FwSizeType total = this->m_tlmHistory.count();
        for (FwSizeType i = 0; i < total; i++) {
            EmgTlmHistory::Sample sample;
            if (!this->m_tlmHistory.get(i, sample) || (sample.id != id) || sample.truncated ||
                (sample.size != static_cast<FwSizeType>(sizeof(T)))) {
                continue;
            }
            Fw::TlmBuffer buffer;
            // The sample is untruncated and sizeof(T) bytes, which is far below the buffer's capacity
            const Fw::SerializeStatus setStatus =
                buffer.setBuff(sample.bytes, static_cast<Fw::Serializable::SizeType>(sample.size));
            FW_ASSERT(setStatus == Fw::FW_SERIALIZE_OK, static_cast<FwAssertArgType>(setStatus));
            T value = T();
            if (emgDecodeTlm<T>(buffer, value) && (value == expected)) {
                return true;
            }
        }
        return false;
    }

    //! True if the runner may accept a command that changes where the run starts
    bool isRunnerQuiescent() const;

    //! The event reason for a control file problem
    static Emg_ControlFileError controlFileReason(EmgControlFileStatus status);

    //! The event reason for a suite problem
    static Emg_SuiteLoadError suiteLoadReason(EmgSuiteProblem problem);

    //! Move the runner to a new state and report it
    void setRunnerState(Emg_RunnerState runnerState);

    //! Begin a run from the persisted position
    //! \return false if the runner is not configured or the control file cannot be used
    bool beginRun();

    //! Do one step of the runner: count a wait down, or run one test
    void stepRunner();

    //! Tests that have failed in the run so far, to tell whether the test just run failed
    U32 testsFailedSoFar();

    //! Run the test the runner chose and account for its result
    void runChosenTest(const EmgNext& chosen);

    //! Start a run by itself, once per boot, if auto-start is on and the control file exists
    void maybeAutoStart();

    //! End the run: unload, report, and leave the position where it is
    void endRun(bool stopped);

    //! Report why the runner stopped on a control file or suite problem, and end the run
    void failRun(const EmgNext& next);

    //! Account for a reset that happened while a run was under way, once, at the start of resuming
    void accountForReset();

    //! True if STOP has been requested since the run began; clears nothing
    bool stopRequested() const;

  private:
    // ----------------------------------------------------------------------
    // Member variables
    // ----------------------------------------------------------------------

    FwEnumStoreType m_memId;        //!< Identifier the persistent state was allocated under
    Fw::MemAllocator* m_allocator;  //!< Allocator that provided m_block, retained for deallocation
    EmgPersistentBlock* m_block;    //!< Persistent state and FATAL log; points into the allocation
    FwSizeType m_stateSize;         //!< Size of the allocation as provided
    //! Current state of the test runner. EMG's thread writes it; STOP reads it on the sender's thread. The raw enum is
    //! held because the generated class is not trivially copyable, which std::atomic requires.
    std::atomic<Emg_RunnerState::T> m_runnerState;
    EmgEventHistory m_history;      //!< events seen on eventPktIn
    EmgCmdTracker m_cmdTracker;     //!< the command a test is waiting on
    U32 m_nextContext;              //!< context given to the next command a test sends
    EmgTlmHistory m_tlmHistory;     //!< telemetry samples seen on tlmTapIn
    EmgControlFile m_controlFile;  //!< the plan
    EmgLog m_log;                  //!< the run's log file, open only while a run is under way and logging is on
    char m_logDirectory[Svc::EmgCfg::MAX_PATH_LEN];  //!< where run logs are written; empty until configured
    EmgRunner m_runner;  //!< chooses tests and loads suites; does nothing until configureRunner()
    char m_dpDirectory[Svc::EmgCfg::MAX_PATH_LEN];      //!< where data products are written; empty until configured
    EmgDpReader m_dpReader;                             //!< the data product a test is stepping through, if any
    FwSizeType m_dpOffset;                              //!< bytes of data read or skipped from it, for reports
    U32 m_waitTicks;                                    //!< ticks left in the wait between tests
    char m_suiteName[Svc::EmgCfg::MAX_SUITE_NAME_LEN];  //!< suite reported as started, so SuiteStarted is sent once
    U32 m_suiteTestsRun;                                //!< tests of the current suite that have run in this run
    U32 m_suiteTestsFailed;                             //!< of those, tests that failed
    bool m_resetAccounted;                              //!< whether a reset has already been accounted for this boot
    bool m_autoStartTried;   //!< whether auto-start has already made its one attempt this boot
    bool m_keepHistoryOnce;  //!< FATALs saved before a reset were put in the history; keep them for the first test
    std::atomic<bool> m_stopRequested;  //!< STOP was received and the run has not ended; STOP sets it on the caller's thread
};

template <>
EmgDpStatus Emg::dpRead<U8>(U8& value);
template <>
EmgDpStatus Emg::dpRead<U16>(U16& value);
template <>
EmgDpStatus Emg::dpRead<U32>(U32& value);
template <>
EmgDpStatus Emg::dpRead<U64>(U64& value);
template <>
EmgDpStatus Emg::dpRead<F32>(F32& value);
template <>
EmgDpStatus Emg::dpRead<F64>(F64& value);

}  // namespace Svc

#endif
