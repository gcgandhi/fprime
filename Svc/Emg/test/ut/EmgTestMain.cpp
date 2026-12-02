// ======================================================================
// \title  EmgTestMain.cpp
// \brief  Unit test entry point for Svc::Emg
// ======================================================================

#include <gtest/gtest.h>
#include "EmgTester.hpp"
#include "STest/Random/Random.hpp"

TEST(PersistentState, ColdStartInitializes) {
    Svc::EmgTester().coldStartInitializes();
}
TEST(PersistentState, NotRecoverableInitializesEvenIfIntact) {
    Svc::EmgTester().notRecoverableInitializesEvenIfIntact();
}
TEST(PersistentState, WarmResumeKeepsState) {
    Svc::EmgTester().warmResumeKeepsState();
}
TEST(PersistentState, CorruptMagicInitializes) {
    Svc::EmgTester().corruptMagicInitializes();
}
TEST(PersistentState, CorruptCrcInitializes) {
    Svc::EmgTester().corruptCrcInitializes();
}
TEST(PersistentState, CorruptRangeInitializes) {
    Svc::EmgTester().corruptRangeInitializes();
}
TEST(PersistentState, CleanupReturnsMemory) {
    Svc::EmgTester().cleanupReturnsMemory();
}

TEST(PersistentState, RangeChecksEachField) {
    Svc::EmgTester().rangeChecksEachField();
}

TEST(Events, HistoryRecordsAndCounts) {
    Svc::EmgTester().historyRecordsAndCounts();
}
TEST(Events, HistoryMatchesArguments) {
    Svc::EmgTester().historyMatchesArguments();
}
TEST(Events, HistoryTruncatesLongArguments) {
    Svc::EmgTester().historyTruncatesLongArguments();
}
TEST(Events, HistoryRejectsBadPackets) {
    Svc::EmgTester().historyRejectsBadPackets();
}
TEST(Events, HistoryClearsWhenFull) {
    Svc::EmgTester().historyClearsWhenFull();
}
TEST(Events, HistoryClear) {
    Svc::EmgTester().historyClear();
}
TEST(Events, EventPacketRecorded) {
    Svc::EmgTester().eventPacketRecorded();
}
TEST(Events, EventPacketCleared) {
    Svc::EmgTester().eventPacketCleared();
}
TEST(Events, EventPacketDropped) {
    Svc::EmgTester().eventPacketDropped();
}
TEST(Events, EventPacketNotAnEvent) {
    Svc::EmgTester().eventPacketNotAnEvent();
}
TEST(Events, VerifyEventFound) {
    Svc::EmgTester().verifyEventFound();
}
TEST(Events, VerifyEventArguments) {
    Svc::EmgTester().verifyEventArguments();
}
TEST(Events, VerifyEventTimesOut) {
    Svc::EmgTester().verifyEventTimesOut();
}
TEST(Events, VerifyEventArrivesLate) {
    Svc::EmgTester().verifyEventArrivesLate();
}
TEST(Events, VerifyEventAbsent) {
    Svc::EmgTester().verifyEventAbsent();
}
TEST(Events, VerifyEventAbsentFails) {
    Svc::EmgTester().verifyEventAbsentFails();
}
TEST(Events, FatalsSaved) {
    Svc::EmgTester().fatalsSaved();
}
TEST(Events, FatalsWrap) {
    Svc::EmgTester().fatalsWrap();
}
TEST(Events, FatalsReportedAfterReset) {
    Svc::EmgTester().fatalsReportedAfterReset();
}
TEST(Events, TelemetryWritten) {
    Svc::EmgTester().telemetryWritten();
}

TEST(Audit, StopFromATest) {
    Svc::EmgTester().stopFromATest();
}
TEST(Audit, TypedEventArgs) {
    Svc::EmgTester().typedEventArgs();
}
TEST(Audit, TypedEventArgsMismatch) {
    Svc::EmgTester().typedEventArgsMismatch();
}
TEST(Audit, TypedEventArgsTooLarge) {
    Svc::EmgTester().typedEventArgsTooLarge();
}
TEST(Audit, TypedEventArgsString) {
    Svc::EmgTester().typedEventArgsString();
}
TEST(Audit, MacrosCaptureLine) {
    Svc::EmgTester().macrosCaptureLine();
}
TEST(Audit, SuiteEventsAndTelemetry) {
    Svc::EmgTester().suiteEventsAndTelemetry();
}
TEST(Audit, SuiteEventsForTwoSuites) {
    Svc::EmgTester().suiteEventsForTwoSuites();
}
TEST(Audit, SuiteResultCountsFailures) {
    Svc::EmgTester().suiteResultCountsFailures();
}
TEST(Audit, HistoryAddSynthetic) {
    Svc::EmgTester().historyAddSynthetic();
}
TEST(Audit, HistorySyntheticClearsWhenFull) {
    Svc::EmgTester().historySyntheticClearsWhenFull();
}
TEST(Audit, FatalsPutBackInHistory) {
    Svc::EmgTester().fatalsPutBackInHistory();
}
TEST(Audit, FatalsKeptForFirstTestOnly) {
    Svc::EmgTester().fatalsKeptForFirstTestOnly();
}
TEST(Audit, NoFatalsMeansNoKeep) {
    Svc::EmgTester().noFatalsMeansNoKeep();
}
TEST(Audit, TelemetrySamplesClearedAfterTest) {
    Svc::EmgTester().telemetrySamplesClearedAfterTest();
}

TEST(Scenarios, RandomUserActions) {
    // Random sequences of START, STOP, ticks and start points, each step checked against a model of the runner. The
    // seed is printed, and a failure can be repeated by writing it to a file named "seed" in the working directory.
    Svc::EmgTester().randomScenario(400);
}

TEST(General, ExpectTruePasses) {
    Svc::EmgTester().expectTruePasses();
}
TEST(General, ExpectTrueFails) {
    Svc::EmgTester().expectTrueFails();
}
TEST(General, ExpectFalseBothWays) {
    Svc::EmgTester().expectFalseBothWays();
}
TEST(General, WaitTakesTime) {
    Svc::EmgTester().waitTakesTime();
}
TEST(General, WaitZeroReturnsAtOnce) {
    Svc::EmgTester().waitZeroReturnsAtOnce();
}
TEST(General, AddErrorsFailsTheTest) {
    Svc::EmgTester().addErrorsFailsTheTest();
}
TEST(General, AddErrorsSaturates) {
    Svc::EmgTester().addErrorsSaturates();
}

TEST(Telemetry, TlmHistoryRecords) {
    Svc::EmgTester().tlmHistoryRecords();
}
TEST(Telemetry, TlmHistoryWraps) {
    Svc::EmgTester().tlmHistoryWraps();
}
TEST(Telemetry, TlmHistoryTruncates) {
    Svc::EmgTester().tlmHistoryTruncates();
}
TEST(Telemetry, TlmHistoryClear) {
    Svc::EmgTester().tlmHistoryClear();
}
TEST(Telemetry, WaitFallsBackToPauses) {
    Svc::EmgTester().waitFallsBackToPauses();
}
TEST(Telemetry, WaitExpires) {
    Svc::EmgTester().waitExpires();
}
TEST(Telemetry, VerifyTlmExact) {
    Svc::EmgTester().verifyTlmExact();
}
TEST(Telemetry, VerifyTlmMismatch) {
    Svc::EmgTester().verifyTlmMismatch();
}
TEST(Telemetry, VerifyTlmWrongSize) {
    Svc::EmgTester().verifyTlmWrongSize();
}
TEST(Telemetry, VerifyTlmNoValue) {
    Svc::EmgTester().verifyTlmNoValue();
}
TEST(Telemetry, VerifyTlmNotConnected) {
    Svc::EmgTester().verifyTlmNotConnected();
}
TEST(Telemetry, VerifyTlmArrivesLate) {
    Svc::EmgTester().verifyTlmArrivesLate();
}
TEST(Telemetry, VerifyTlmMasked) {
    Svc::EmgTester().verifyTlmMasked();
}
TEST(Telemetry, VerifyTlmNear) {
    Svc::EmgTester().verifyTlmNear();
}
TEST(Telemetry, VerifyTlmNearDefaultTolerance) {
    Svc::EmgTester().verifyTlmNearDefaultTolerance();
}
TEST(Telemetry, VerifyTlmNearRejectsNan) {
    Svc::EmgTester().verifyTlmNearRejectsNan();
}
TEST(Telemetry, GetTlmReads) {
    Svc::EmgTester().getTlmReads();
}
TEST(Telemetry, GetTlmFails) {
    Svc::EmgTester().getTlmFails();
}
TEST(Telemetry, TlmSeenFindsEarlierValue) {
    Svc::EmgTester().tlmSeenFindsEarlierValue();
}
TEST(Telemetry, TlmSeenMissesUnsentValue) {
    Svc::EmgTester().tlmSeenMissesUnsentValue();
}
TEST(Telemetry, TlmTapRecordsAndForwards) {
    Svc::EmgTester().tlmTapRecordsAndForwards();
}
TEST(Telemetry, TlmSamplesClear) {
    Svc::EmgTester().tlmSamplesClear();
}

TEST(ControlLine, LineAll) {
    Svc::EmgTester().lineAll();
}
TEST(ControlLine, LineList) {
    Svc::EmgTester().lineList();
}
TEST(ControlLine, LineRanges) {
    Svc::EmgTester().lineRanges();
}
TEST(ControlLine, LineTolerantOfWhiteSpace) {
    Svc::EmgTester().lineTolerantOfWhiteSpace();
}
TEST(ControlLine, LineBlankAndComment) {
    Svc::EmgTester().lineBlankAndComment();
}
TEST(ControlLine, LineBadSyntax) {
    Svc::EmgTester().lineBadSyntax();
}
TEST(ControlLine, LineBadNumbers) {
    Svc::EmgTester().lineBadNumbers();
}
TEST(ControlLine, LineNameLimits) {
    Svc::EmgTester().lineNameLimits();
}
TEST(ControlLine, LinePathNamesRefused) {
    Svc::EmgTester().linePathNamesRefused();
}
TEST(ControlLine, LineTooManyTests) {
    Svc::EmgTester().lineTooManyTests();
}
TEST(ControlLine, LineDuplicates) {
    Svc::EmgTester().lineDuplicates();
}
TEST(ControlLine, LineLargestNumbers) {
    Svc::EmgTester().lineLargestNumbers();
}
TEST(ControlFile, FileReadsByTestLine) {
    Svc::EmgTester().fileReadsByTestLine();
}
TEST(ControlFile, FileMissing) {
    Svc::EmgTester().fileMissing();
}
TEST(ControlFile, FileBadLine) {
    Svc::EmgTester().fileBadLine();
}
TEST(ControlFile, FileLongLine) {
    Svc::EmgTester().fileLongLine();
}
TEST(ControlFile, FileNoTrailingNewline) {
    Svc::EmgTester().fileNoTrailingNewline();
}
TEST(ControlFile, FileCount) {
    Svc::EmgTester().fileCount();
}
TEST(ControlFile, FileTooManyLines) {
    Svc::EmgTester().fileTooManyLines();
}
TEST(ControlFile, FileUnreadable) {
    Svc::EmgTester().fileUnreadable();
}
TEST(ControlFile, FilePathTooLong) {
    Svc::EmgTester().filePathTooLong();
}
TEST(Loader, LoaderLoadsLooksUpUnloads) {
    Svc::EmgTester().loaderLoadsLooksUpUnloads();
}
TEST(Loader, LoaderMissingFile) {
    Svc::EmgTester().loaderMissingFile();
}
TEST(Loader, LoaderNotAnObject) {
    Svc::EmgTester().loaderNotAnObject();
}
TEST(Loader, LoaderNameTooLong) {
    Svc::EmgTester().loaderNameTooLong();
}
TEST(Loader, LoaderUnknownSymbol) {
    Svc::EmgTester().loaderUnknownSymbol();
}
TEST(Loader, LoaderUnloadWhenNotLoaded) {
    Svc::EmgTester().loaderUnloadWhenNotLoaded();
}
TEST(VxWorksLoader, VxLoadsAndUnloads) {
    Svc::EmgTester().vxLoadsAndUnloads();
}
TEST(VxWorksLoader, VxLoadSequence) {
    Svc::EmgTester().vxLoadSequence();
}
TEST(VxWorksLoader, VxNamesAndPaths) {
    Svc::EmgTester().vxNamesAndPaths();
}
TEST(VxWorksLoader, VxMissingFile) {
    Svc::EmgTester().vxMissingFile();
}
TEST(VxWorksLoader, VxOpenFails) {
    Svc::EmgTester().vxOpenFails();
}
TEST(VxWorksLoader, VxLoadModuleFails) {
    Svc::EmgTester().vxLoadModuleFails();
}
TEST(VxWorksLoader, VxNamesTooLong) {
    Svc::EmgTester().vxNamesTooLong();
}
TEST(VxWorksLoader, VxLookupFindsAndMisses) {
    Svc::EmgTester().vxLookupFindsAndMisses();
}
TEST(VxWorksLoader, VxLookupWhenNotLoaded) {
    Svc::EmgTester().vxLookupWhenNotLoaded();
}
TEST(VxWorksLoader, VxUnloadFailureCounted) {
    Svc::EmgTester().vxUnloadFailureCounted();
}
TEST(VxWorksLoader, VxUnloadWhenNotLoaded) {
    Svc::EmgTester().vxUnloadWhenNotLoaded();
}
TEST(VxWorksLoader, VxSlotsFillAndFree) {
    Svc::EmgTester().vxSlotsFillAndFree();
}
TEST(VxWorksLoader, VxDestructorUnloads) {
    Svc::EmgTester().vxDestructorUnloads();
}
TEST(VxWorksLoader, VxWorksWithRunner) {
    Svc::EmgTester().vxWorksWithRunner();
}

TEST(Runner, RunnerWalksAllTests) {
    Svc::EmgTester().runnerWalksAllTests();
}
TEST(Runner, RunnerListAndRanges) {
    Svc::EmgTester().runnerListAndRanges();
}
TEST(Runner, RunnerResumesFromPosition) {
    Svc::EmgTester().runnerResumesFromPosition();
}
TEST(Runner, RunnerUnconfiguredIsRefused) {
    Svc::EmgTester().runnerUnconfiguredIsRefused();
}
TEST(Runner, RunnerSuiteMissing) {
    Svc::EmgTester().runnerSuiteMissing();
}
TEST(Runner, RunnerBadSuiteTable) {
    Svc::EmgTester().runnerBadSuiteTable();
}
TEST(Runner, RunnerMissingTest) {
    Svc::EmgTester().runnerMissingTest();
}
TEST(Runner, RunnerControlErrors) {
    Svc::EmgTester().runnerControlErrors();
}
TEST(Runner, RunnerCleanupOnlyWhenPresent) {
    Svc::EmgTester().runnerCleanupOnlyWhenPresent();
}
TEST(Runner, RunnerKeepsSuiteLoadedWithinALine) {
    Svc::EmgTester().runnerKeepsSuiteLoadedWithinALine();
}
TEST(Runner, RunnerAdvanceReportsUnreadableLine) {
    Svc::EmgTester().runnerAdvanceReportsUnreadableLine();
}
TEST(Runner, RunnerDirectoryTooLong) {
    Svc::EmgTester().runnerDirectoryTooLong();
}

TEST(Runner, RunnerLoadStatusesMapped) {
    Svc::EmgTester().runnerLoadStatusesMapped();
}
TEST(Runner, RunnerRegisterNameTooLong) {
    Svc::EmgTester().runnerRegisterNameTooLong();
}
TEST(Runner, RunnerNoRegisterFunction) {
    Svc::EmgTester().runnerNoRegisterFunction();
}
TEST(Runner, RunnerLastPossibleLine) {
    Svc::EmgTester().runnerLastPossibleLine();
}
TEST(Reasons, ReasonsForControlFile) {
    Svc::EmgTester().reasonsForControlFile();
}
TEST(Reasons, ReasonsForSuite) {
    Svc::EmgTester().reasonsForSuite();
}
TEST(Run, RunFinishedBeforeFirstTest) {
    Svc::EmgTester().runFinishedBeforeFirstTest();
}
TEST(Run, RunUnreadableControlFile) {
    Svc::EmgTester().runUnreadableControlFile();
}

TEST(Commands, SetStartPoint) {
    Svc::EmgTester().setStartPoint();
}
TEST(Commands, SetStartPointZeroIsOne) {
    Svc::EmgTester().setStartPointZeroIsOne();
}
TEST(Commands, SetVerbosity) {
    Svc::EmgTester().setVerbosity();
}
TEST(Commands, SetVerbosityInvalid) {
    Svc::EmgTester().setVerbosityInvalid();
}
TEST(Commands, SetAutoStart) {
    Svc::EmgTester().setAutoStart();
}
TEST(Commands, SetAutoStartInvalid) {
    Svc::EmgTester().setAutoStartInvalid();
}
TEST(Commands, SetStartPointAcceptedWhenFinished) {
    Svc::EmgTester().setStartPointAcceptedWhenFinished();
}
TEST(Commands, SetStartPointRefusedWhileRunning) {
    Svc::EmgTester().setStartPointRefusedWhileRunning();
}
TEST(Commands, StopAccepted) {
    Svc::EmgTester().stopAccepted();
}

TEST(Run, RunWholeSuite) {
    Svc::EmgTester().runWholeSuite();
}
TEST(Run, RunCountsPassAndFail) {
    Svc::EmgTester().runCountsPassAndFail();
}
TEST(Run, RunWaitsBetweenTests) {
    Svc::EmgTester().runWaitsBetweenTests();
}
TEST(Run, RunEmitsEventsAndTelemetry) {
    Svc::EmgTester().runEmitsEventsAndTelemetry();
}
TEST(Run, RunClearsHistoryAroundTests) {
    Svc::EmgTester().runClearsHistoryAroundTests();
}
TEST(Run, RunSuiteNotFound) {
    Svc::EmgTester().runSuiteNotFound();
}
TEST(Run, RunMissingTestReported) {
    Svc::EmgTester().runMissingTestReported();
}
TEST(Run, RunControlLineGoesBad) {
    Svc::EmgTester().runControlLineGoesBad();
}
TEST(Run, RunStopBetweenTests) {
    Svc::EmgTester().runStopBetweenTests();
}
TEST(Run, RunStopDuringTest) {
    Svc::EmgTester().runStopDuringTest();
}
TEST(Run, RunStopBeforeTick) {
    Svc::EmgTester().runStopBeforeTick();
}
TEST(Run, RunAgainAfterFinishing) {
    Svc::EmgTester().runAgainAfterFinishing();
}
TEST(Run, RunAgainResetsCounts) {
    Svc::EmgTester().runAgainResetsCounts();
}
TEST(Run, RunFromStartPoint) {
    Svc::EmgTester().runFromStartPoint();
}
TEST(Run, RunPositionSavedBeforeTest) {
    Svc::EmgTester().runPositionSavedBeforeTest();
}
TEST(Run, RunResumesAfterResetExpected) {
    Svc::EmgTester().runResumesAfterResetExpected();
}
TEST(Run, RunResumesAfterResetUnexpected) {
    Svc::EmgTester().runResumesAfterResetUnexpected();
}
TEST(Run, RunNoResetWhenNothingWasRunning) {
    Svc::EmgTester().runNoResetWhenNothingWasRunning();
}
TEST(Run, RunResetExpectedClearedAtRunEnd) {
    Svc::EmgTester().runResetExpectedClearedAtRunEnd();
}
TEST(Run, RunAutoStart) {
    Svc::EmgTester().runAutoStart();
}
TEST(Run, RunAutoStartOnlyOnce) {
    Svc::EmgTester().runAutoStartOnlyOnce();
}
TEST(Run, RunAutoStartWaitsForFile) {
    Svc::EmgTester().runAutoStartWaitsForFile();
}
TEST(Run, RunAutoStartOffByDefault) {
    Svc::EmgTester().runAutoStartOffByDefault();
}
TEST(Run, RunAutoStartFailureNotRepeated) {
    Svc::EmgTester().runAutoStartFailureNotRepeated();
}
TEST(Run, RunTickWhileIdleDoesNothing) {
    Svc::EmgTester().runTickWhileIdleDoesNothing();
}
TEST(Run, SetResetExpectedPersists) {
    Svc::EmgTester().setResetExpectedPersists();
}
TEST(ResetRequest, RequestResetDeclaresBeforeSending) {
    Svc::EmgTester().requestResetDeclaresBeforeSending();
}
TEST(ResetRequest, RequestResetNotConnected) {
    Svc::EmgTester().requestResetNotConnected();
}
TEST(ResetRequest, RequestResetThenResume) {
    Svc::EmgTester().requestResetThenResume();
}
TEST(ResetRequest, RequestResetNotACheckWhenSent) {
    Svc::EmgTester().requestResetNotACheckWhenSent();
}
TEST(ResetRequest, RequestResetPlatformDoesNothing) {
    Svc::EmgTester().requestResetPlatformDoesNothing();
}

TEST(Run, RunRunnerStateReported) {
    Svc::EmgTester().runRunnerStateReported();
}
TEST(Run, RunLastLineEndsRun) {
    Svc::EmgTester().runLastLineEndsRun();
}
TEST(Commanding, TrackerMatchesContextAndOpcode) {
    Svc::EmgTester().trackerMatchesContextAndOpcode();
}
TEST(Commanding, TrackerIgnoresUnarmed) {
    Svc::EmgTester().trackerIgnoresUnarmed();
}
TEST(Commanding, TrackerKeepsFirstAnswer) {
    Svc::EmgTester().trackerKeepsFirstAnswer();
}
TEST(Commanding, TrackerDisarmDropsAnswer) {
    Svc::EmgTester().trackerDisarmDropsAnswer();
}
TEST(Commanding, TrackerRearmDiscardsOldAnswer) {
    Svc::EmgTester().trackerRearmDiscardsOldAnswer();
}
TEST(Commanding, CmdSentAndAnswered) {
    Svc::EmgTester().cmdSentAndAnswered();
}
TEST(Commanding, CmdPacketMatchesDispatcherDecoding) {
    Svc::EmgTester().cmdPacketMatchesDispatcherDecoding();
}
TEST(Commanding, CmdNoArguments) {
    Svc::EmgTester().cmdNoArguments();
}
TEST(Commanding, CmdManyArguments) {
    Svc::EmgTester().cmdManyArguments();
}
TEST(Commanding, CmdStringArgument) {
    Svc::EmgTester().cmdStringArgument();
}
TEST(Commanding, CmdWrongResponse) {
    Svc::EmgTester().cmdWrongResponse();
}
TEST(Commanding, CmdExpectedFailureResponse) {
    Svc::EmgTester().cmdExpectedFailureResponse();
}
TEST(Commanding, CmdTimesOut) {
    Svc::EmgTester().cmdTimesOut();
}
TEST(Commanding, CmdAnswersLate) {
    Svc::EmgTester().cmdAnswersLate();
}
TEST(Commanding, CmdLateAnswerNotTakenForNext) {
    Svc::EmgTester().cmdLateAnswerNotTakenForNext();
}
TEST(Commanding, CmdNotConnected) {
    Svc::EmgTester().cmdNotConnected();
}
TEST(Commanding, CmdTooLarge) {
    Svc::EmgTester().cmdTooLarge();
}
TEST(Commanding, CmdContextsAreUnique) {
    Svc::EmgTester().cmdContextsAreUnique();
}
TEST(Commanding, CmdAnswerFromAnotherThread) {
    Svc::EmgTester().cmdAnswerFromAnotherThread();
}
TEST(Commanding, CmdAnswerForOtherOpcodeIgnored) {
    Svc::EmgTester().cmdAnswerForOtherOpcodeIgnored();
}
TEST(Commanding, CmdContextWraps) {
    Svc::EmgTester().cmdContextWraps();
}
TEST(Commanding, CmdCountedInCategory) {
    Svc::EmgTester().cmdCountedInCategory();
}

TEST(Start, StartRefusedUnconfigured) {
    Svc::EmgTester().startRefusedUnconfigured();
}
TEST(Start, StartRefusedWhileRunning) {
    Svc::EmgTester().startRefusedWhileRunning();
}
TEST(Start, StartControlFileMissing) {
    Svc::EmgTester().startControlFileMissing();
}
TEST(Start, StartControlFileBadLine) {
    Svc::EmgTester().startControlFileBadLine();
}
TEST(Start, StartControlFileEmpty) {
    Svc::EmgTester().startControlFileEmpty();
}
TEST(Start, StartControlFileTooLong) {
    Svc::EmgTester().startControlFileTooLong();
}
TEST(Start, StartOtherControlFileErrors) {
    Svc::EmgTester().startOtherControlFileErrors();
}

TEST(PassThrough, PortsWithoutHandlersAreHarmless) {
    Svc::EmgTester().portsWithoutHandlersAreHarmless();
}
TEST(PassThrough, Ping) {
    Svc::EmgTester().ping();
}
TEST(PassThrough, FatalForwarded) {
    Svc::EmgTester().fatalForwarded();
}
TEST(PassThrough, TlmForwarded) {
    Svc::EmgTester().tlmForwarded();
}

TEST(PassThrough, UnconnectedForwardsAreHarmless) {
    Svc::EmgTester().unconnectedForwardsAreHarmless();
}

TEST(VxWorksLoaderDeathTest, VxHandleFromElsewhereIsCaught) {
    // A handle that is not one of the loader's slots must be refused loudly, never acted on: it would unload a
    // module the loader does not own
    EXPECT_DEATH(Svc::EmgTester().vxHandleFromElsewhereIsCaught(), "Assert");
}

int main(int argc, char* argv[]) {
    ::testing::InitGoogleTest(&argc, argv);
    STest::Random::seed();
    return RUN_ALL_TESTS();
}
