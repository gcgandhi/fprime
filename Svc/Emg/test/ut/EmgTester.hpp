// ======================================================================
// \title  EmgTester.hpp
// \brief  Unit tests for Svc::Emg
// ======================================================================

#ifndef Svc_EmgTester_HPP
#define Svc_EmgTester_HPP

#include "Fw/Types/MemAllocator.hpp"
#include "Svc/Emg/Emg.hpp"
#include "Svc/Emg/EmgCmdTracker.hpp"
#include "Svc/Emg/EmgControlFile.hpp"
#include "Svc/Emg/EmgControlLine.hpp"
#include "Svc/Emg/EmgDataProduct.hpp"
#include "Svc/Emg/EmgEventHistory.hpp"
#include "Svc/Emg/EmgGTestBase.hpp"
#include "Svc/Emg/EmgPosixSuiteLoader.hpp"
#include "Svc/Emg/EmgRunner.hpp"
#include "Svc/Emg/EmgTlmHistory.hpp"
#include "Svc/Emg/EmgVxWorksSuiteLoader.hpp"
#include "Svc/Emg/EmgWait.hpp"

namespace Svc {

//! Allocator whose memory survives deallocation, to stand in for memory that survives a reset
class RecoverableAllocator : public Fw::MemAllocator {
  public:
    RecoverableAllocator();
    ~RecoverableAllocator() override = default;

    void* allocate(const FwEnumStoreType identifier,
                   FwSizeType& size,
                   bool& recoverable,
                   FwSizeType alignment) override;
    void deallocate(const FwEnumStoreType identifier, void* ptr) override;

    //! Memory handed out, which a test may corrupt
    U8* memory();

    //! Value reported as recoverable
    bool m_reportRecoverable;
    //! Allocations made
    U32 m_allocations;
    //! Deallocations made
    U32 m_deallocations;

  private:
    //! Larger than any state, so the test can also see over-allocation is tolerated
    static constexpr FwSizeType SIZE = 4096;
    alignas(std::max_align_t) U8 m_storage[SIZE];
};

//! The random-scenario rules read and drive the tester's internals, as the tester does for the component
class EmgRule;
class StartRule;
class TickRule;
class StopRule;
class StartPointRule;

class EmgTester : public EmgGTestBase {
    friend class EmgRule;
    friend class StartRule;
    friend class TickRule;
    friend class StopRule;
    friend class StartPointRule;

  public:
    static constexpr FwSizeType TEST_INSTANCE_QUEUE_DEPTH = 10;
    static constexpr FwEnumStoreType TEST_MEM_ID = 7;
    static constexpr FwEnumStoreType TEST_INSTANCE_ID = 0;

    EmgTester();
    ~EmgTester();

    // ----------------------------------------------------------------------
    // Persistent state
    // ----------------------------------------------------------------------
    void coldStartInitializes();
    void notRecoverableInitializesEvenIfIntact();
    void warmResumeKeepsState();
    void corruptMagicInitializes();
    void corruptCrcInitializes();
    void corruptRangeInitializes();
    void cleanupReturnsMemory();
    void rangeChecksEachField();

    // ----------------------------------------------------------------------
    // Event history
    // ----------------------------------------------------------------------
    void historyRecordsAndCounts();
    void historyMatchesArguments();
    void historyTruncatesLongArguments();
    void historyRejectsBadPackets();
    void historyClearsWhenFull();
    void historyClear();
    void eventPacketRecorded();
    void eventPacketCleared();
    void eventPacketDropped();
    void eventPacketNotAnEvent();
    void verifyEventFound();
    void verifyEventArguments();
    void verifyEventTimesOut();
    void verifyEventArrivesLate();
    void verifyEventAbsent();
    void verifyEventAbsentFails();
    void fatalsSaved();
    void fatalsWrap();
    void fatalsReportedAfterReset();
    void fatalsTornSlotSkipped();
    void fatalsDamageKeepsState();
    void fatalsConcurrentWriters();
    void telemetryWritten();

    // ----------------------------------------------------------------------
    // General checks
    // ----------------------------------------------------------------------
    void expectTruePasses();
    void expectTrueFails();
    void expectFalseBothWays();
    void waitTakesTime();
    void waitZeroReturnsAtOnce();
    void addErrorsFailsTheTest();
    void addErrorsSaturates();
    void stopFromATest();
    void typedEventArgs();
    void typedEventArgsMismatch();
    void typedEventArgsTooLarge();
    void typedEventArgsString();
    void macrosCaptureLine();
    void suiteEventsAndTelemetry();
    void suiteEventsForTwoSuites();
    void suiteResultCountsFailures();
    void historyAddSynthetic();
    void historySyntheticClearsWhenFull();
    void fatalsPutBackInHistory();
    void fatalsKeptForFirstTestOnly();
    void noFatalsMeansNoKeep();
    void telemetrySamplesClearedAfterTest();

    //! The component's runner state, for the model to compare against
    Emg_RunnerState runnerState() const { return Emg_RunnerState(this->component.m_runnerState.load()); }

    //! Random user actions against a model of the runner, for at most maxSteps steps
    void randomScenario(U32 maxSteps);

    // ----------------------------------------------------------------------
    // Telemetry
    // ----------------------------------------------------------------------
    void tlmHistoryRecords();
    void tlmHistoryWraps();
    void eventHistoryCorruptCountOnAdd();
    void eventHistoryCorruptCountOnCountById();
    void eventHistoryCorruptCountOnFind();
    void eventHistoryCorruptArgSizeOnFind();
    void tlmHistoryCorruptHeadOnAdd();
    void tlmHistoryCorruptCountOnAdd();
    void tlmHistoryCorruptHeadOnGet();
    void tlmHistoryCorruptCountOnGet();
    void tlmHistoryTruncates();
    void tlmHistoryClear();
    void waitExpires();
    void waitFallsBackToPauses();
    void verifyTlmExact();
    void verifyTlmMismatch();
    void verifyTlmWrongSize();
    void verifyTlmNoValue();
    void verifyTlmNotConnected();
    void verifyTlmArrivesLate();
    void verifyTlmMasked();
    void verifyTlmNear();
    void verifyTlmNearRejectsNan();
    void verifyTlmNearDefaultTolerance();
    void getTlmReads();
    void getTlmFails();
    void tlmSeenFindsEarlierValue();
    void tlmSeenMissesUnsentValue();
    void tlmTapRecordsAndForwards();
    void tlmSamplesClear();

    // ----------------------------------------------------------------------
    // Control line and control file
    // ----------------------------------------------------------------------
    void lineAll();
    void lineList();
    void lineRanges();
    void lineTolerantOfWhiteSpace();
    void lineBlankAndComment();
    void lineBadSyntax();
    void lineBadNumbers();
    void lineNameLimits();
    void linePathNamesRefused();
    void lineTooManyTests();
    void lineDuplicates();
    void lineLargestNumbers();
    void fileReadsByTestLine();
    void fileMissing();
    void fileBadLine();
    void fileLongLine();
    void fileNoTrailingNewline();
    void fileCount();
    void fileTooManyLines();
    void filePathTooLong();
    void fileUnreadable();

    // ----------------------------------------------------------------------
    // Loader
    // ----------------------------------------------------------------------
    void loaderLoadsLooksUpUnloads();
    void loaderMissingFile();
    void loaderNotAnObject();
    void loaderNameTooLong();
    void loaderUnknownSymbol();
    void loaderUnloadWhenNotLoaded();

    // ----------------------------------------------------------------------
    // Data products
    // ----------------------------------------------------------------------
    void dpFindNewest();
    void dpFindRespectsNotBefore();
    void dpFindIgnoresOtherIdsAndNames();
    void dpFindEmptyAndMissingDirectory();
    void dpFindTooManyFiles();
    void dpFindNameParsing();
    void dpOpenReadsHeader();
    void dpOpenBadHeaderHash();
    void dpOpenBadDescriptor();
    void dpOpenNameMismatch();
    void dpOpenShortFile();
    void dpOpenSizeDisagreesWithFile();
    void dpOpenTooLarge();
    void dpOpenMissingFile();
    void dpReadValuesInOrder();
    void dpReadAcrossChunkBoundaries();
    void dpReadFloats();
    void dpReadPastEnd();
    void dpSkipAcrossChunks();
    void dpFinishChecksHash();
    void dpFinishBadHash();
    void dpFinishAfterPartialRead();
    void dpLargeProduct();
    void dpReopenResetsState();
    void dpEmptyProduct();
    void dpFindPathTooLong();
    void dpReadFailsWhenFileShrinks();
    void dpFinishFailsWhenFileShrinks();

    // ----------------------------------------------------------------------
    // Data product test API, through the component
    // ----------------------------------------------------------------------
    void dpApiFindsAndOpens();
    void dpApiWaitsForLateProduct();
    void dpApiNotFound();
    void dpApiNotConfigured();
    void dpApiTimeNotBefore();
    void dpApiAbsentPasses();
    void dpApiAbsentFailsWhenPresent();
    void dpApiHeaderChecks();
    void dpApiValuesInOrder();
    void dpApiNearAndBytes();
    void dpApiStringMatches();
    void dpApiStringMismatch();
    void dpApiValueMismatchClosesProduct();
    void dpApiEndRequiresAllConsumed();
    void dpApiEndChecksHash();
    void dpApiCheckWhole();
    void dpApiSkipThenValue();
    void dpApiPastEnd();
    void dpApiNoProductOpen();
    void dpApiOpenReplacesPrevious();
    void dpApiClosedAtCleanup();
    void dpApiOffsetReported();
    void dpApiCountedInCategory();
    void dpApiConfigureTooLong();
    void dpApiMacros();
    void dpApiDirectoryUnreadable();

    // ----------------------------------------------------------------------
    // Run log
    // ----------------------------------------------------------------------
    //! Enable the log in a fresh directory under the scratch directory, and run a plan to its end
    void runLogged(const char* directoryName,
                   const char* plan,
                   U8 verbosity,
                   char* directory,
                   FwSizeType directorySize);

    void logPathFits();
    void logPathTooLong();
    void logWritesTimestampedLines();
    void logAppendsOnReopen();
    void logTruncatesLongLine();
    void logStopsAtCap();
    void logNotOpenRefuses();
    void logOpenFailures();
    void logWriteFailureClosesLog();
    void logCloseIsSafe();
    void logOffByDefault();
    void logEnableCommand();
    void logEnableCommandDisable();
    void logRunWritesResults();
    void logVerbosityZero();
    void logVerbosityOne();
    void logVerbosityTwo();
    void logNotConfigured();
    void logDirectoryUnusable();
    void logResumeAppends();
    void logSuiteLine();
    void logEnableDuringRun();
    void logDisableClosesLog();
    void logFullEvent();
    void logPersistentRange();
    void logNewRunNewFile();
    void logDpFailureLogged();
    void logFailRunLogged();

    // ----------------------------------------------------------------------
    // VxWorks loader, against a fake of the VxWorks calls
    // ----------------------------------------------------------------------
    void vxLoadsAndUnloads();
    void vxLoadSequence();
    void vxNamesAndPaths();
    void vxMissingFile();
    void vxOpenFails();
    void vxLoadModuleFails();
    void vxNamesTooLong();
    void vxLookupFindsAndMisses();
    void vxLookupWhenNotLoaded();
    void vxUnloadFailureCounted();
    void vxUnloadWhenNotLoaded();
    void vxSlotsFillAndFree();
    void vxDestructorUnloads();
    void vxHandleFromElsewhereIsCaught();
    void vxWorksWithRunner();

    // ----------------------------------------------------------------------
    // Runner
    // ----------------------------------------------------------------------
    void runnerWalksAllTests();
    void runnerListAndRanges();
    void runnerResumesFromPosition();
    void runnerUnconfiguredIsRefused();
    void runnerSuiteMissing();
    void runnerBadSuiteTable();
    void runnerMissingTest();
    void runnerControlErrors();
    void runnerCleanupOnlyWhenPresent();
    void runnerKeepsSuiteLoadedWithinALine();
    void runnerAdvanceReportsUnreadableLine();
    void runnerDirectoryTooLong();
    void runnerLoadStatusesMapped();
    void runnerRegisterNameTooLong();
    void runnerNoRegisterFunction();
    void runnerLastPossibleLine();
    void reasonsForControlFile();
    void reasonsForSuite();
    void runFinishedBeforeFirstTest();
    void runUnreadableControlFile();

    // ----------------------------------------------------------------------
    // Commanding
    // ----------------------------------------------------------------------
    void trackerMatchesContextAndOpcode();
    void trackerIgnoresUnarmed();
    void trackerKeepsFirstAnswer();
    void trackerDisarmDropsAnswer();
    void trackerRearmDiscardsOldAnswer();
    void cmdSentAndAnswered();
    void cmdPacketMatchesDispatcherDecoding();
    void cmdNoArguments();
    void cmdManyArguments();
    void cmdStringArgument();
    void cmdWrongResponse();
    void cmdExpectedFailureResponse();
    void cmdTimesOut();
    void cmdAnswersLate();
    void cmdLateAnswerNotTakenForNext();
    void cmdNotConnected();
    void cmdTooLarge();
    void cmdContextsAreUnique();
    void cmdAnswerFromAnotherThread();
    void cmdAnswerForOtherOpcodeIgnored();
    void cmdContextWraps();
    void cmdCountedInCategory();

    // ----------------------------------------------------------------------
    // Running tests
    // ----------------------------------------------------------------------
    void runWholeSuite();
    void runCountsPassAndFail();
    void runWaitsBetweenTests();
    void runEmitsEventsAndTelemetry();
    void runRestoresThrottledEvents();
    void commandsRefusedWhenQueueFull();
    void runClearsHistoryAroundTests();
    void runSuiteNotFound();
    void runMissingTestReported();
    void runControlLineGoesBad();
    void runStopBetweenTests();
    void runStopDuringTest();
    void runStopBeforeTick();
    void runAgainAfterFinishing();
    void runAgainResetsCounts();
    void runFromStartPoint();
    void runPositionSavedBeforeTest();
    void runResumesAfterResetExpected();
    void runResumesAfterResetUnexpected();
    void runNoResetWhenNothingWasRunning();
    void runResetExpectedClearedAtRunEnd();
    void runAutoStart();
    void runAutoStartOnlyOnce();
    void runAutoStartWaitsForFile();
    void runAutoStartOffByDefault();
    void runAutoStartFailureNotRepeated();
    void runTickWhileIdleDoesNothing();
    void setResetExpectedPersists();
    void requestResetDeclaresBeforeSending();
    void requestResetNotConnected();
    void requestResetThenResume();
    void requestResetNotACheckWhenSent();
    void requestResetPlatformDoesNothing();
    void runRunnerStateReported();
    void runLastLineEndsRun();

    // ----------------------------------------------------------------------
    // Commands
    // ----------------------------------------------------------------------
    void setStartPoint();
    void setStartPointZeroTestIsFirstOfLine();
    void setVerbosity();
    void setVerbosityInvalid();
    void setAutoStart();
    void setAutoStartInvalid();
    void setStartPointRefusedWhileRunning();
    void setStartPointAcceptedWhenFinished();
    void stopAccepted();
    void startRefusedUnconfigured();
    void startRefusedWhileRunning();
    void startControlFileMissing();
    void startControlFileBadLine();
    void startControlFileEmpty();
    void startControlFileTooLong();
    void startOtherControlFileErrors();

    // ----------------------------------------------------------------------
    // Pass-through ports
    // ----------------------------------------------------------------------
    void ping();
    void portsWithoutHandlersAreHarmless();
    void fatalForwarded();
    void tlmForwarded();
    void unconnectedForwardsAreHarmless();

  private:
    void from_resetRequest_handler(FwIndexType portNum) override;

    //! What the reset request saw when it arrived
    struct ResetSeen {
        U32 count;              //!< requests received
        bool intactAtArrival;   //!< persistent state was valid when the request arrived
        U32 expectedAtArrival;  //!< resetExpected as it was in memory when the request arrived
    };

    void from_cmdOut_handler(FwIndexType portNum, Fw::ComBuffer& data, U32 context) override;

    //! What cmdOut was last given, and how to answer it
    struct CmdSeen {
        U32 count;                            //!< packets sent
        FwOpcodeType opcode;                  //!< opcode of the last
        U32 context;                          //!< context of the last
        U32 contexts[8];                      //!< contexts of the first few, to see they differ
        U8 args[FW_CMD_ARG_BUFFER_MAX_SIZE];  //!< argument bytes of the last; as large as a command can carry
        FwSizeType argSize;                   //!< bytes in args
        bool answerNow;                       //!< answer inside the handler, as a fast dispatcher would
        Fw::CmdResponse answer;               //!< the answer to give
        FwOpcodeType answerOpcode;            //!< opcode to answer with (differs from the command to test a mismatch)
        bool answerWithOtherOpcode;           //!< use answerOpcode instead of the command's
        U32 answerContextOffset;              //!< added to the context in the answer, to test a mismatch
    };

    void from_pingOut_handler(FwIndexType portNum, U32 key) override;
    void from_fatalOut_handler(FwIndexType portNum, FwEventIdType Id) override;
    Fw::TlmValid from_tlmGet_handler(FwIndexType portNum,
                                     FwChanIdType id,
                                     Fw::Time& timeTag,
                                     Fw::TlmBuffer& val) override;

    //! Make tlmGet report this serialized value for channel id
    void setChannel(FwChanIdType id, const U8* bytes, FwSizeType size);

    void from_tlmTapOut_handler(FwIndexType portNum, FwChanIdType id, Fw::Time& timeTag, Fw::TlmBuffer& val) override;

    void connectPorts();
    void initComponents();

    void configureFresh();
    //! Write a data product file into the scratch directory and return its path
    //!
    //! The data section is filled by fill(index) for each of dataSize bytes, so a test knows what every byte is. The
    //! file is written with Fw::DpContainer, as DpWriter does, so it is a real product.
    void writeProduct(const char* subdirectory,
                      FwDpIdType id,
                      U32 seconds,
                      U32 microseconds,
                      FwSizeType dataSize,
                      U8 (*fill)(FwSizeType),
                      EmgDpFile& file);
    //! Configure the runner with a plan written to the scratch directory
    void configureRunnerWith(const char* plan);
    //! Send one tick and run it
    void tick();
    //! Send ticks until the runner reaches the state, or give up
    //! \return true if it got there
    bool tickUntil(Emg_RunnerState target, U32 maxTicks);
    //! Write text to a file in the scratch directory and return its path in path
    void writeFile(const char* name, const char* text, char* path, FwSizeType pathSize);
    //! The scratch directory for files a test writes
    const char* scratchDir();
    //! Send an event packet with the given id and serialized args through eventPktIn
    void sendEvent(FwEventIdType id, const U8* args, FwSizeType argSize);
    void dispatch();
    EmgPersistentState& persistent();
    EmgFatalLog& fatals();

    Emg component;
    RecoverableAllocator allocator;
    U32 m_pingKey;
    FwEventIdType m_fatalId;
    FwChanIdType m_tlmId;
    FwChanIdType m_getId;      //!< channel tlmGet will answer
    U8 m_getBytes[16];         //!< its serialized value
    FwSizeType m_getSize;      //!< size of that value
    bool m_getHasValue;        //!< whether it has one
    U32 m_getCalls;            //!< times tlmGet was called
    U32 m_getCallsUntilValue;  //!< calls that find no value before it appears
    CmdSeen m_cmd;             //!< what cmdOut was last given, and how to answer it
    ResetSeen m_reset;         //!< what resetRequest was given
};

}  // namespace Svc

#endif
