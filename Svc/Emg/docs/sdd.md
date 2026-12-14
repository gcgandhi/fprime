# Svc::Emg Component

## 1. Introduction

`Svc::Emg` (Event Monitor Generator) is an onboard integration-test harness. It loads test suites on the flight
processor and runs them. Tests verify events and telemetry, send commands, and declare expected resets. State needed
to resume a run after a reset is kept in memory from an `Fw::MemAllocator`.

Test suites are not linked into the deployment. Each suite is a separately built shared object that EMG loads at run
time, looks up a registration function in, runs, and unloads. The registration function is `<suite>_emg_register`,
declared `extern "C"` so that its name is not mangled and every loader can find it by the same string. Loading goes
through the `EmgSuiteLoader` interface. This version provides a POSIX `dlopen` implementation, which serves Linux and
also builds on macOS, where the file extension is `.dylib`. A relocatable `.o` cannot be loaded that way, so suites
must be linked as shared objects. A VxWorks loader, which loads `.o` files, is described in section 5.

Behavior that affects users:

- Events arrive as `Fw::LogPacket`s through a `Svc.ComSplitter` tap on the EventManager `PktSend` stream, so severity
  is not available. Events filtered by EventManager are not visible to EMG.
- Telemetry is read with `Fw.TlmGet`, which returns the current value of a channel. An optional tap on `tlmTapIn`
  also records every value sent, so a test can check that a value was ever seen.
- A test can check the data products a deployment writes, by reading the product files in the data product
  directory (section 6). It does not ask `Svc::DpCatalog`, which has no interface to query.
- A run can leave a plain text log file (section 7).
- The component never delays. Only test code blocks, and only EMG's own thread.
- A suite runs in the same process and with the same privileges as EMG. The suite directory must be protected as
  flight software is.

**Why it is in `Svc`, and how it is kept out of flight.** EMG is a framework component because it needs the FATAL
announce path (`fatalIn` and `fatalOut`), the event, telemetry and command streams, and the persistent-state allocator,
which a deployment-level utility would have to wire up again. It runs code only after `configureRunner()` has been called with a control file and a loader; without that, `START`
refuses. The friend hook in section 4.1 is not in EMG: it is a line that a component adds for itself if it wants to be
tested. The build option `FPRIME_ENABLE_EMG` (`cmake/options.cmake`) is OFF by default, so a deployment builds none of
EMG, its loaders or its tests unless it sets `-DFPRIME_ENABLE_EMG=ON`. The POSIX loader includes `dlfcn.h` and is not
restricted by platform, and EMG does not link `dl`, so a deployment that turns it on for a platform without `dlopen`
gets a build failure instead of a component that cannot load.

### 1.1 Context

EMG sits beside the flight software in a deployment. It reads what the system reports (events, telemetry, data product
files), drives the system with commands, and runs suites that it loads from disk. The labels on the arrows are EMG's
port names.

```mermaid
flowchart LR
    Operator["Operator / GDS"]
    EMG["Svc::Emg"]

    subgraph FSW["Flight software in the deployment"]
        Ev["Event stream<br/>(split by Svc.ComSplitter)"]
        Chan["Channel store"]
        TlmS["Telemetry stream"]
        Disp["Command dispatcher"]
        Fatal["FATAL announce path"]
        Plat["Platform reset"]
    end

    subgraph Disk["Files and memory"]
        Dp["Data product directory"]
        Ctl["Control file"]
        Suites["Suite directory"]
        Logs["Run log directory"]
        Mem["Recoverable memory<br/>(Fw::MemAllocator)"]
    end

    Loader["EmgSuiteLoader<br/>dlopen or loadModule"]
    Suite["Loaded suite<br/>(shared object or .o)"]

    Operator -- "START, STOP, SET_*" --> EMG
    EMG -- "events, telemetry" --> Operator

    Ev -- "eventPktIn" --> EMG
    Chan -- "tlmGet" --> EMG
    TlmS -- "tlmTapIn" --> EMG
    EMG -- "tlmTapOut" --> TlmS
    EMG -- "cmdOut" --> Disp
    Disp -- "cmdResponseIn" --> EMG
    Fatal -- "fatalIn" --> EMG
    EMG -- "fatalOut" --> Fatal
    EMG -- "resetRequest" --> Plat

    Dp -- "read directly" --> EMG
    Ctl -- "read once per test" --> EMG
    EMG -- "writes" --> Logs
    Mem -- "restored at start" --> EMG
    EMG -- "run position, counts,<br/>FATAL log" --> Mem

    EMG -- "load, lookup, unload" --> Loader
    Loader -- "opens from" --> Suites
    Loader --> Suite
    Suite -- "test API calls" --> EMG
```

A deployment connects the ports its suites need. A check that needs a port that is not connected fails and is reported
(`CommandNotSent` with `NOT_CONNECTED` for `cmdOut`, `ResetNotConnected` for `resetRequest`). `tlmTapIn` and `tlmTapOut` are
optional: without the tap, a test cannot check that a value was ever seen. The data product directory, the control file,
the suites and the logs are reached through `Os::File` and the loader, not through ports.

## 2. Requirements

| Requirement | Description | Verification | Tests |
|---|---|---|---|
| REQ-EMG-001 | `Svc::Emg` shall obtain the memory for its persistent state once, in `configure()`, from an `Fw::MemAllocator`, and shall not allocate afterwards. | Unit Test, Inspection | PersistentState.ColdStartInitializes, PersistentState.CleanupReturnsMemory |
| REQ-EMG-002 | `Svc::Emg` shall treat its persistent state as valid, and resume from it, only when the allocator reports the memory as recoverable and the stored magic number, version and CRC are correct. Otherwise it shall initialize the state and emit `PersistentStateInitialized`. | Unit Test | PersistentState.NotRecoverableInitializesEvenIfIntact, PersistentState.WarmResumeKeepsState, PersistentState.CorruptMagicInitializes, PersistentState.CorruptCrcInitializes, PersistentState.CorruptRangeInitializes |
| REQ-EMG-003 | `Svc::Emg` shall assert that every stored index or count read from persistent state is within range before using it. | Unit Test | PersistentState.RangeChecksEachField, PersistentState.CorruptRangeInitializes |
| REQ-EMG-004 | `Svc::Emg` shall accept event packets on `eventPktIn`, decode each as an `Fw::LogPacket`, and record its id, time tag and argument bytes in an event history of `EmgCfg::MAX_EVENTS` entries. An undecodable packet shall be dropped and reported with `EventPacketDropped`. | Unit Test | Events.HistoryRecordsAndCounts, Events.HistoryRejectsBadPackets, Events.EventPacketRecorded, Events.EventPacketDropped, Events.EventPacketNotAnEvent, Events.HistoryTruncatesLongArguments |
| REQ-EMG-005 | When the event history is full, `Svc::Emg` shall discard all recorded events, emit `EventHistoryCleared`, and then record the new event. | Unit Test | Events.HistoryClearsWhenFull, Events.EventPacketCleared |
| REQ-EMG-006 | `Svc::Emg` shall let a test verify that an event with a given id was recorded, optionally with expected argument values, given either as raw bytes or as typed values serialized as the event serializes them, waiting up to a test-supplied timeout. Verifying that an event was not recorded shall also be supported. | Unit Test | Events.HistoryMatchesArguments, Events.VerifyEventFound, Events.VerifyEventArguments, Events.VerifyEventTimesOut, Events.VerifyEventArrivesLate, Events.VerifyEventAbsent, Events.VerifyEventAbsentFails, Audit.TypedEventArgs, Audit.TypedEventArgsMismatch, Audit.TypedEventArgsTooLarge, Audit.TypedEventArgsString, Audit.MacrosCaptureLine |
| REQ-EMG-007 | `Svc::Emg` shall let a test count recorded events by id and clear the event history. It shall clear the event history and the telemetry tap's samples before and after each test, except that the first test after a reset keeps the FATALs put back in the history. | Unit Test | Events.HistoryRecordsAndCounts, Events.HistoryClear, Events.VerifyEventAbsentFails, Run.RunClearsHistoryAroundTests, Audit.TelemetrySamplesClearedAfterTest, Audit.FatalsKeptForFirstTestOnly |
| REQ-EMG-008 | `Svc::Emg` shall save the id of each FATAL event announced on `fatalIn` into a log in memory that survives a reset, keeping the latest `EmgCfg::MAX_FATALS_SAVED`, without taking a lock, and shall then forward it on `fatalOut`. The log shall be validated apart from the rest of the persistent state, so damage to one does not discard the other, and a saved id that was torn or overwritten shall be skipped. After a reset it shall report the saved ids with `SavedFatal`, once each, and put each back in the event history so a test can verify it. | Unit Test | Events.FatalsSaved, Events.FatalsWrap, Events.FatalsTornSlotSkipped, Events.FatalsDamageKeepsState, Events.FatalsConcurrentWriters, Events.FatalsReportedAfterReset, Audit.FatalsPutBackInHistory, Audit.FatalsKeptForFirstTestOnly, Audit.NoFatalsMeansNoKeep, PassThrough.FatalForwarded, PassThrough.UnconnectedForwardsAreHarmless |
| REQ-EMG-009 | `Svc::Emg` shall let a test get a telemetry channel's current value through `tlmGet`, and verify it equals an expected value, waiting up to a test-supplied timeout. Integer checks shall support an optional bit mask and floating-point checks a tolerance. | Unit Test | Telemetry.VerifyTlmExact, Telemetry.VerifyTlmMismatch, Telemetry.VerifyTlmArrivesLate, Telemetry.VerifyTlmMasked, Telemetry.VerifyTlmNear, Telemetry.VerifyTlmNearRejectsNan, Telemetry.GetTlmReads |
| REQ-EMG-010 | `Svc::Emg` shall record a failed check, rather than a match, when a channel has never been written, when `tlmGet` is not connected, or when the value's serialized size is not the size of the type the test expects. | Unit Test | Telemetry.VerifyTlmWrongSize, Telemetry.VerifyTlmNoValue, Telemetry.VerifyTlmNotConnected, Telemetry.GetTlmFails |
| REQ-EMG-011 | `Svc::Emg` shall record the last value seen per channel from `tlmTapIn`, forward each value on `tlmTapOut`, and let a test verify that a value was ever seen. | Unit Test | Telemetry.TlmSeenFindsEarlierValue, Telemetry.TlmSeenMissesUnsentValue, Telemetry.TlmTapRecordsAndForwards, Telemetry.TlmSamplesClear, Telemetry.TlmHistoryRecords, Telemetry.TlmHistoryWraps, Telemetry.TlmHistoryTruncates, PassThrough.TlmForwarded |
| REQ-EMG-012 | `Svc::Emg` shall let a test send a command through `cmdOut`, tagged with a unique context, and match the response received on `cmdResponseIn` by that context. The check shall pass when the response is the one the test expects, and fail on a different response or on timeout. | Unit Test, Integration Test | Commanding.CmdSentAndAnswered, Commanding.CmdPacketMatchesDispatcherDecoding, Commanding.CmdWrongResponse, Commanding.CmdExpectedFailureResponse, Commanding.CmdTimesOut, Commanding.CmdAnswersLate, Commanding.CmdLateAnswerNotTakenForNext, Commanding.CmdNotConnected, Commanding.CmdTooLarge, Commanding.CmdContextsAreUnique, Commanding.Tracker* |
| REQ-EMG-013 | `Svc::Emg` shall read the test control file, with lines of the form `<suite> all` or `<suite> <n>[-<m>][,...]` and `#` comment lines, up to `EmgCfg::MAX_CONTROL_LINES` lines and `EmgCfg::MAX_TESTS_PER_SUITE` tests per suite. A missing, unopenable, malformed or empty file shall be reported with `ControlFileFailed`, and shall end the run. | Unit Test | ControlLine.*, ControlFile.*, Start.StartControlFileMissing, Start.StartControlFileBadLine, Start.StartControlFileEmpty, Start.StartControlFileTooLong |
| REQ-EMG-014 | `Svc::Emg` shall run the tests named by the control file, in order, one per runner step. For each suite it shall load the suite's object file from the configured directory through the platform loader, look up the suite's registration function by name, and call it to obtain the suite's tests. A suite whose file is missing, fails to load, or lacks the registration function shall be reported with `SuiteLoadFailed` and shall end the run. | Unit Test | Runner.RunnerWalksAllTests, Runner.RunnerListAndRanges, Runner.RunnerSuiteMissing, Runner.RunnerBadSuiteTable, Runner.RunnerMissingTest, Run.RunSuiteNotFound, Run.RunMissingTestReported, Loader.* |
| REQ-EMG-015 | `Svc::Emg` shall report a test as passed if and only if no check failed during it, emitting `TestPassed` or `TestFailed` with the number of checks and errors, and shall keep per-run counts of tests run, passed, failed and total errors. | Unit Test | Run.RunCountsPassAndFail, Run.RunWholeSuite, Run.RunAgainResetsCounts |
| REQ-EMG-016 | `Svc::Emg` shall wait `EmgCfg::WAIT_BETWEEN_TESTS_SEC` seconds between tests, counted in `schedIn` ticks, and shall not block its thread to do so. | Unit Test, Inspection | Run.RunWaitsBetweenTests |
| REQ-EMG-017 | The `START` command shall begin a run from the persisted start point, and shall be ignored with `CommandIgnored` unless the runner is idle or finished. | Unit Test, Integration Test | Start.StartRefusedUnconfigured, Start.StartRefusedWhileRunning, Run.RunWholeSuite, Run.RunAgainAfterFinishing |
| REQ-EMG-018 | The `STOP` command, and a test's call to `stop()`, shall end the run after the test in progress finishes, and shall take effect while a test is running. Each shall emit `StopRequested`. | Unit Test, Integration Test | Commands.StopAccepted, Run.RunStopBetweenTests, Run.RunStopDuringTest, Run.RunStopBeforeTick, Audit.StopFromATest |
| REQ-EMG-019 | The `SET_START_POINT` command shall set the suite line and test number the next run starts at, treating a suite line of zero as 1 and a test number of zero as the first test the line names, and emit `StartPointSet` with the values in effect. | Unit Test | Commands.SetStartPoint, Commands.SetStartPointZeroTestIsFirstOfLine, Commands.SetStartPointAcceptedWhenFinished, Commands.SetStartPointRefusedWhileRunning, Run.RunFromStartPoint |
| REQ-EMG-020 | The `SET_AUTO_START` command shall set whether `Svc::Emg` starts a run by itself when the control file exists, and `SET_VERBOSITY` shall store a verbosity level of 0 to 2, which sets how much the run log holds (REQ-EMG-040), refusing a higher one. They shall emit `AutoStartSet` and `VerbositySet`. | Unit Test | Commands.SetAutoStart, Commands.SetAutoStartInvalid, Commands.SetVerbosity, Commands.SetVerbosityInvalid, Run.RunAutoStart* |
| REQ-EMG-021 | `Svc::Emg` shall let a test declare that a reset is expected, shall persist the declaration, and shall on the next start detect a reset, emitting `ResumedAfterReset` with whether it was expected. An unexpected reset shall add an error to the run and emit `UnexpectedReset`. | Unit Test | Run.RunResumesAfterResetExpected, Run.RunResumesAfterResetUnexpected, Run.RunNoResetWhenNothingWasRunning, Run.RunResetExpectedClearedAtRunEnd, Run.SetResetExpectedPersists |
| REQ-EMG-022 | After a reset, `Svc::Emg` shall resume the run at the persisted next test, and shall retain the persisted per-category error counts. | Unit Test | Run.RunResumesAfterResetExpected, Run.RunResumesAfterResetUnexpected, Run.RunPositionSavedBeforeTest, Runner.RunnerResumesFromPosition, ResetRequest.RequestResetThenResume |
| REQ-EMG-023 | `Svc::Emg` shall let a test request a reset through `resetRequest`, and shall emit `ResetNotConnected` if the port is not connected. | Unit Test | ResetRequest.* |
| REQ-EMG-024 | `Svc::Emg` shall report its runner state, current suite, current suite line and test, and run counts as telemetry, report each suite with `SuiteStarted` and `SuiteResult`, and report each failed check with `CheckFailed`, identifying the check category, the id checked and the source line. | Unit Test | Run.RunEmitsEventsAndTelemetry, Run.RunRunnerStateReported, Events.TelemetryWritten, Events.VerifyEventArguments, Audit.SuiteEventsAndTelemetry, Audit.SuiteEventsForTwoSuites, Audit.SuiteResultCountsFailures |
| REQ-EMG-025 | `Svc::Emg` shall perform every event, telemetry and command data-path operation in bounded time, using fixed-size storage whose sizes come from `EmgCfg`. | Inspection | none: bounded storage and bounded loops are checked by reading the code |
| REQ-EMG-026 | `Svc::Emg` shall reach the operating system's object loading only through an `EmgSuiteLoader` interface with load, symbol lookup and unload operations on an opaque handle, which exposes no type specific to one platform's loader. A platform is supported by providing an implementation of it. | Unit Test, Inspection | Runner.RunnerBadSuiteTable, Runner.RunnerLoadStatusesMapped, Loader.* |
| REQ-EMG-027 | `Svc::Emg` shall pass the loader the suite directory and the suite name, not a file path, so that each loader chooses the file name its platform requires. The POSIX loader shall use `dlopen`, `dlsym` and `dlclose` and load `<directory>/<suite>.so` (`.dylib` on macOS). | Unit Test | Loader.LoaderLoadsLooksUpUnloads, Loader.LoaderMissingFile, Loader.LoaderNotAnObject, Loader.LoaderNameTooLong, Loader.LoaderUnknownSymbol, Loader.LoaderUnloadWhenNotLoaded |
| REQ-EMG-028 | `Svc::Emg` shall unload a suite's object file when its last test finishes, when the run ends, or when the run is stopped, after calling the suite's optional cleanup function if it has one. | Unit Test | Runner.RunnerWalksAllTests, Runner.RunnerCleanupOnlyWhenPresent, Runner.RunnerKeepsSuiteLoadedWithinALine |
| REQ-EMG-029 | `Svc::Emg` shall take one suite directory in `configureRunner()` and load every suite named in the control file from it. It shall look up the suite's registration function by the unmangled name `<suite>_emg_register` and its optional cleanup function by `<suite>_emg_cleanup`. | Unit Test | Runner.RunnerWalksAllTests, Runner.RunnerDirectoryTooLong, Runner.RunnerNoRegisterFunction, Runner.RunnerRegisterNameTooLong |
| REQ-EMG-030 | The table returned by a suite's registration function shall carry a layout version. `Svc::Emg` shall reject a suite whose version it does not support, reporting `SuiteLoadFailed` with `REGISTER_FAILED`. | Unit Test | Runner.RunnerBadSuiteTable |
| REQ-EMG-031 | `Svc::Emg` shall let a test request a system reset, declaring the reset as expected and writing that to memory, with a valid CRC, before the request is sent. Ending a run shall clear the declaration. | Unit Test | ResetRequest.RequestResetDeclaresBeforeSending, ResetRequest.RequestResetThenResume, ResetRequest.RequestResetPlatformDoesNothing, Run.RunResetExpectedClearedAtRunEnd |
| REQ-EMG-032 | `Svc::Emg` shall refuse a test's command that does not fit in a command packet, sending nothing and reporting `CommandNotSent`. | Unit Test | Commanding.CmdTooLarge |
| REQ-EMG-033 | `Svc::Emg` shall provide a VxWorks `EmgSuiteLoader` that loads `<directory>/<suite>.o` with the VxWorks module loader, closes the file whether or not it loaded, finds functions in the system symbol table, and unloads a module by the name of its object file and its directory. | Unit Test | VxWorksLoader.VxLoadsAndUnloads, VxWorksLoader.VxLoadSequence, VxWorksLoader.VxNamesAndPaths, VxWorksLoader.VxOpenFails, VxWorksLoader.VxLoadModuleFails, VxWorksLoader.VxLookupFindsAndMisses, VxWorksLoader.VxWorksWithRunner |
| REQ-EMG-034 | The VxWorks loader shall refuse a directory or suite name that does not fit, a suite whose file is missing, and a load when every slot is in use, without opening anything it cannot also release. It shall free a suite's slot when it unloads it even if VxWorks refuses, counting the refusal, and shall unload any suite still loaded when it is destroyed. A handle that is not one of its own shall be refused with an assert. | Unit Test | VxWorksLoader.VxNamesTooLong, VxWorksLoader.VxMissingFile, VxWorksLoader.VxSlotsFillAndFree, VxWorksLoader.VxUnloadFailureCounted, VxWorksLoader.VxUnloadWhenNotLoaded, VxWorksLoader.VxDestructorUnloads, VxWorksLoaderDeathTest.VxHandleFromElsewhereIsCaught |
| REQ-EMG-035 | `Svc::Emg` shall let a test check a condition it worked out itself, wait without checking anything, and count failures its own code found, with the count held at the largest value rather than wrapped. | Unit Test | General.ExpectTruePasses, General.ExpectTrueFails, General.ExpectFalseBothWays, General.WaitTakesTime, General.WaitZeroReturnsAtOnce, General.AddErrorsFailsTheTest, General.AddErrorsSaturates |
| REQ-EMG-036 | `Svc::Emg` shall find a data product by id in a directory given to `configureDataProducts()`, by the product file names alone, choosing the newest whose time is at or after a time the test gives. It shall examine at most `EmgCfg::MAX_DP_FILES_SCANNED` entries, and shall report a directory with more than that, a directory it cannot read, and a path that does not fit, instead of choosing a product. | Unit Test | DataProduct.DpFindNewest, DataProduct.DpFindRespectsNotBefore, DataProduct.DpFindIgnoresOtherIdsAndNames, DataProduct.DpFindEmptyAndMissingDirectory, DataProduct.DpFindTooManyFiles, DataProduct.DpFindNameParsing, DataProduct.DpFindPathTooLong, DataProductApi.DpApiConfigureTooLong, DataProductApi.DpApiDirectoryUnreadable |
| REQ-EMG-037 | `Svc::Emg` shall open a product only if its header hash is correct, its header parses as a data product, its name and its header agree on id and time, and the file is exactly the header, the data size the header states, and the two hashes. It shall refuse a product larger than `EmgCfg::MAX_DP_BYTES`, and shall never hold a product in memory: the only product-sized buffer is `EmgCfg::DP_CHUNK_BYTES`. | Unit Test | DataProduct.DpOpenReadsHeader, DataProduct.DpOpenBadHeaderHash, DataProduct.DpOpenBadDescriptor, DataProduct.DpOpenNameMismatch, DataProduct.DpOpenShortFile, DataProduct.DpOpenSizeDisagreesWithFile, DataProduct.DpOpenTooLarge, DataProduct.DpOpenMissingFile, DataProduct.DpEmptyProduct, DataProduct.DpLargeProduct |
| REQ-EMG-038 | `Svc::Emg` shall read a product's data in order, as big-endian integers and floating-point values, bytes and skips, in chunks, correctly where a value crosses a chunk boundary, and shall never read past the data size the header states. It shall check the hash of the data as the bytes are read, and report a damaged product when the last byte is read, or when the test asks for the whole product to be checked. | Unit Test | DataProduct.DpReadValuesInOrder, DataProduct.DpReadAcrossChunkBoundaries, DataProduct.DpReadFloats, DataProduct.DpReadPastEnd, DataProduct.DpSkipAcrossChunks, DataProduct.DpFinishChecksHash, DataProduct.DpFinishBadHash, DataProduct.DpFinishAfterPartialRead, DataProduct.DpReopenResetsState, DataProduct.DpReadFailsWhenFileShrinks, DataProduct.DpFinishFailsWhenFileShrinks |
| REQ-EMG-039 | `Svc::Emg` shall let a test check that a data product exists, waiting up to a timeout for one to be written, and that one is absent over a whole window, and shall check the header's priority, time tag and data size and the values in the data in order, the string and bytes included, with every byte of the data accounted for by a read or a skip before the end. Each check shall count in the `DATA_PRODUCT` category and report a failure with `DpCheckFailed`, giving the product id, the problem and the data offset, and a failure shall close the product so that no later check reads from a place the test no longer knows. | Unit Test | DataProductApi.DpApiFindsAndOpens, DataProductApi.DpApiWaitsForLateProduct, DataProductApi.DpApiNotFound, DataProductApi.DpApiNotConfigured, DataProductApi.DpApiTimeNotBefore, DataProductApi.DpApiAbsentPasses, DataProductApi.DpApiAbsentFailsWhenPresent, DataProductApi.DpApiHeaderChecks, DataProductApi.DpApiValuesInOrder, DataProductApi.DpApiNearAndBytes, DataProductApi.DpApiStringMatches, DataProductApi.DpApiStringMismatch, DataProductApi.DpApiValueMismatchClosesProduct, DataProductApi.DpApiEndRequiresAllConsumed, DataProductApi.DpApiEndChecksHash, DataProductApi.DpApiCheckWhole, DataProductApi.DpApiSkipThenValue, DataProductApi.DpApiPastEnd, DataProductApi.DpApiNoProductOpen, DataProductApi.DpApiOpenReplacesPrevious, DataProductApi.DpApiClosedAtCleanup, DataProductApi.DpApiOffsetReported, DataProductApi.DpApiCountedInCategory, DataProductApi.DpApiMacros |
| REQ-EMG-040 | `Svc::Emg` shall write a run log, when enabled, as one plain text file per run in the directory given to `configureLog()`, named for the time the run began. Each line shall begin with the time, and shall be written to the file before the call returns. It shall hold the run, suite and test results at verbosity 0, add test starts, failed checks and failed data product checks at 1, and add passed checks at 2. | Unit Test | RunLog.LogPathFits, RunLog.LogWritesTimestampedLines, RunLog.LogRunWritesResults, RunLog.LogVerbosityZero, RunLog.LogVerbosityOne, RunLog.LogVerbosityTwo, RunLog.LogDpFailureLogged, RunLog.LogFailRunLogged, RunLog.LogSuiteLine |
| REQ-EMG-041 | The `SET_LOG_ENABLED` command shall turn the run log on or off, emitting `LogEnabledSet`. The setting shall be kept in persistent state, and shall be off after a cold start. Turning it on during a run shall start the log at that point, and turning it off shall close the log. | Unit Test | RunLog.LogOffByDefault, RunLog.LogEnableCommand, RunLog.LogEnableCommandDisable, RunLog.LogEnableDuringRun, RunLog.LogDisableClosesLog, RunLog.LogPersistentRange |
| REQ-EMG-042 | A run that resumes after a reset shall append to the log file it was writing, and a run that does not resume shall start a new one. The name shall be kept in persistent state. | Unit Test | RunLog.LogResumeAppends, RunLog.LogNewRunNewFile, RunLog.LogAppendsOnReopen |
| REQ-EMG-043 | `Svc::Emg` shall keep a log failure from stopping a run. A line longer than `EmgCfg::MAX_LOG_LINE` shall be cut and end in `...`. A file shall not grow past `EmgCfg::MAX_LOG_BYTES`: at the limit one line shall say the log is full, later lines shall be dropped, and `LogFileFailed` shall report the limit once. A log that cannot be configured, created or opened, or whose write fails, shall be reported with `LogFileFailed` and the run shall go on without it. | Unit Test | RunLog.LogTruncatesLongLine, RunLog.LogStopsAtCap, RunLog.LogFullEvent, RunLog.LogNotOpenRefuses, RunLog.LogOpenFailures, RunLog.LogWriteFailureClosesLog, RunLog.LogCloseIsSafe, RunLog.LogNotConfigured, RunLog.LogDirectoryUnusable, RunLog.LogPathTooLong |
| REQ-EMG-044 | `Svc::Emg` shall let a suite add a line to the run log, and shall write the text as it is, never as a format. | Unit Test | RunLog.LogSuiteLine |
| REQ-EMG-045 | `Svc::Emg` shall take no lock on the FATAL path. Its event and telemetry histories, which are written on a sender's thread, shall check their stored indices under their lock but assert only after releasing it, so an assert that becomes a FATAL cannot wait on a lock its own thread holds. A corrupt index shall skip the access it would bound. | Unit Test, Inspection | HistoryDeathTest.EventCountCorruptOnAdd, HistoryDeathTest.EventCountCorruptOnCountById, HistoryDeathTest.EventCountCorruptOnFind, HistoryDeathTest.EventArgSizeCorruptOnFind, HistoryDeathTest.TlmHeadCorruptOnAdd, HistoryDeathTest.TlmCountCorruptOnAdd, HistoryDeathTest.TlmHeadCorruptOnGet, HistoryDeathTest.TlmCountCorruptOnGet, Events.FatalsConcurrentWriters |

## 3. Test runner design

### 3.1 Position and persistence

The runner's position is two numbers kept in persistent state: `nextSuiteLine`, the 1-based number of a test line in
the control file (blank lines and `#` comments are not counted), and `nextTestNum`, the test number to run next in
that suite. `NO_TEST` (0) for the test number means "the first test the line names". `nextSuiteLine == 0` means the
run is over. The position is written, and the CRC updated, **before** a test runs, so a test that resets the system
resumes at the *following* test rather than repeating itself forever.

### 3.2 One step per tick

`schedIn` is a 1 Hz tick. Each tick does at most one of the following, so the work between ticks is bounded and the
runner never waits inside the component:

| Runner state | A tick does |
|---|---|
| IDLE / FINISHED | nothing, unless auto-start applies |
| WAITING | counts the wait down; when it reaches 0, moves to RUNNING |
| RUNNING | loads the suite if needed, runs one test, advances the position, then moves to WAITING, or to FINISHED if no tests remain or STOP was requested |

A suite is announced with `SuiteStarted` as it is loaded (its name, control file line and the number of tests it
registers) and reported with `SuiteResult` when its last chosen test has run, with how many tests ran and how many
failed. The channel `CurrentSuite` holds the name of the suite being run.

Only the test itself blocks, and only EMG's own thread. While a test runs, the queue keeps filling: `schedIn` is
`async ... drop`, which drops a tick only when the queue is full, so ticks that arrive during a test wait and run
after it. A long test therefore uses up part of the wait between the tests that follow. The deployment's queue depth
for EMG should cover the longest test's ticks, pings and commands. When the queue is full, a ping or tick is dropped,
and an asynchronous command is refused: its overflow hook logs `CommandQueueFull` and answers `EXECUTION_ERROR`.

### 3.2.1 Threads and locks

Three input ports are `sync` and run on the sender's thread: `eventPktIn`, `tlmTapIn` and `cmdResponseIn`, and so is
`fatalIn`. `STOP` is a `sync` command too. Everything else runs on EMG's own thread, including the runner, the async
commands and every call a test makes. That split decides what needs protection:

| Data | Written on | Read on | Protection |
|---|---|---|---|
| FATAL log | any thread (`fatalIn`) | EMG's thread | none to wait on: one atomic increment claims a slot (section 3.5) |
| Persistent state | EMG's thread | EMG's thread | none needed |
| Stop flag | the caller's thread (`STOP`) | EMG's thread | `std::atomic<bool>` |
| Run log | EMG's thread | EMG's thread | none needed; `EmgLog` is not thread-safe |
| Event history | the sender's thread | EMG's thread | a mutex in `EmgEventHistory` |
| Telemetry history | the sender's thread | EMG's thread | a mutex in `EmgTlmHistory` |
| Command response | the dispatcher's thread | EMG's thread | a mutex in `EmgCmdTracker` |

The ports are not `guarded`. A guarded port would lock only the handler, and the readers are not handlers, so the
histories would still need their own locking.

An `FW_ASSERT` is a FATAL, and a FATAL can come back to EMG through `eventPktIn` on the thread that asserted. The two
histories therefore never assert while holding their lock. They read the stored count, head or size under the lock and
decide whether it is sound. If it is not, they skip the access it would have bounded, release the lock, and then
assert. The tests install an assert hook that uses the history from inside the assert, which would block forever if the
lock were still held. The command tracker holds no assert under its lock.

A test thread that is not EMG's own must not call the test API: the persistent state and the run log are written
without a lock.

### 3.3 Suite loading

A suite is loaded when the position moves to a suite whose tests are not loaded, and unloaded when its last test
finishes, the run ends, or the run is stopped. Before unloading, `<suite>_emg_cleanup` is called if the suite exports
it. A suite is never left loaded between runs.

### 3.4 Control file edits during a run

The file is read once per test, by line number, and nothing is cached. A file edited while a run is under way is
therefore read as it is at each step. This is deliberate (nothing stale is trusted after a reset) and a limitation
(an edit can move the position), so the file should be left alone while a run is under way.

### 3.5 Reset handling

A run that is in progress when a reset happens is recorded in persistent state (`runInProgress`). On the first
`START` after a reset, or on the first tick if auto-start applies, EMG reports `ResumedAfterReset` with whether the
last test declared the reset through `setResetExpected`. An unexpected reset adds an error in the RESET category and
reports `UnexpectedReset`. The run then continues from the persisted position.

FATAL events announced on `fatalIn` are saved in their own log, three at most, in the same allocation as the persistent
state but validated separately. The FATAL path may run on any thread, including one that is failing, so it takes no lock
and shares no CRC with the state EMG's thread updates. A writer claims a slot with one atomic increment of `head`, which
must be lock-free (checked at compile time), and fills the slot with its id and a check word written last. EMG's thread
alone advances `consumed`. When EMG starts over a valid log it reports each unreported FATAL with `SavedFatal`, oldest
first, skipping any slot that is torn or was overwritten, puts each back in the event history as an event with no
arguments, stamped with the time of the restart because the original time is not saved, and sets `consumed` to `head`
so each is reported once.
The first test of the next run does not have the history cleared before it, so it can `verifyEvent` them.

### 3.6 Commands sent by a test

`sendCmd(opcode, expected, timeoutMs, line, args...)` builds a command packet the way a sequencer does: the packet
descriptor, the opcode, then the arguments with no length in front of them. It sends the packet on `cmdOut` with a
context that is new for every send, and waits for a response on `cmdResponseIn`.

The command dispatcher returns the context it was given, in the sequence field of the response. EMG records a response
only if both the context and the opcode match the command it is waiting on, and only the first. Three consequences:

- A late response to a command that already timed out cannot be taken for the answer to the next one.
- A second response to the same command is dropped.
- Contexts start at 1, skip 0, and wrap from the largest value back to 1.

`cmdResponseIn` is a `sync` input. A blocked test is still inside the `schedIn` handler, so an `async` input would
leave the response in EMG's own queue until the test gave up.

Arguments are serialized as the C++ type they are passed as. Pass each as the type the command declares: a `U8`
argument must be a `U8`, not an `int`, or four bytes are sent and the dispatcher refuses the command.

### 3.7 Resetting the system from a test

`requestReset(line)` writes `resetExpected` to memory, with a valid CRC, **before** it sends on `resetRequest`, because
the reset may happen inside that call and nothing after it is certain to run. It reports `ResetRequested`. The reset
itself is counted once, when the run resumes, so a request is not a check.

If `resetRequest` is not connected nothing can reset the system. EMG then makes no declaration, because one would only
excuse a later reset nobody asked for, reports `ResetNotConnected`, and counts a failed RESET check.

If the platform ignores the request, the declaration stays in force until the run ends, which clears it. A test that
carries on may call `setResetExpected(false)` to withdraw it sooner.

What resets the system is outside EMG. `resetRequest` is a port, and a deployment connects it to whatever resets the
processor on that platform.

### 3.8 Overall flow: loading and reset

This section ties together sections 3.1 to 3.7. The flow below runs from the boot of the process, through a run, to a
test that asks for a reset and the resumption that follows. The step that makes resumption work is marked: the position
is written to recoverable memory before the test runs.

```mermaid
flowchart TD
    Boot(["Process starts: configure()"]) --> Rec{"Memory recoverable,<br/>CRC and ranges valid?"}
    Rec -- "yes" --> Keep["Keep persistent state<br/>(position, counts, runInProgress)"]
    Rec -- "no" --> Init["Initialize persistent state<br/>PersistentStateInitialized"]
    Keep --> Fat{"FATAL log valid?"}
    Init --> Fat
    Fat -- "yes" --> Rep["SavedFatal for each unreported FATAL;<br/>put back in the event history"]
    Fat -- "no" --> Fresh["Initialize FATAL log"]
    Rep --> Idle(["IDLE"])
    Fresh --> Idle

    Idle --> Go{"START command, or<br/>auto-start on a tick"}
    Go --> Begin["beginRun: runner configured?<br/>control file readable, has tests?"]
    Begin -- "no" --> Refuse["ControlFileFailed or<br/>RunnerNotConfigured; stay IDLE"]
    Begin -- "yes" --> Acc{"First run this boot,<br/>and runInProgress set?"}
    Acc -- "yes" --> Resumed["ResumedAfterReset(expected)<br/>unexpected: UnexpectedReset + RESET error"]
    Acc -- "no" --> Pos
    Resumed --> Pos["Position from persistent state<br/>(line 0 becomes line 1)<br/>runInProgress = 1"]
    Pos --> Run(["RUNNING"])

    Run --> Stop1{"STOP requested?"}
    Stop1 -- "yes" --> End
    Stop1 -- "no" --> Next["Read the control file line<br/>at nextSuiteLine"]
    Next --> Kind{"Line result"}
    Kind -- "no more lines" --> End
    Kind -- "read error" --> Fail["failRun: ControlFileFailed"]
    Kind -- "test line" --> Loaded{"Suite already loaded<br/>for this line?"}
    Loaded -- "no" --> Load["Loader opens the suite;<br/>look up name_emg_register;<br/>check the suite table"]
    Load -- "failed" --> Fail2["failRun: SuiteLoadFailed"]
    Load -- "ok" --> Pick
    Loaded -- "yes" --> Pick{"Test named by the line<br/>is in the suite?"}
    Pick -- "no" --> Fail3["failRun: TestNotInSuite"]
    Pick -- "yes" --> Adv["Advance position, update CRC<br/>BEFORE the test runs"]
    Adv --> Test["Run the test<br/>(blocks EMG's thread)"]
    Test --> Rq{"Test called<br/>requestReset?"}
    Rq -- "yes" --> Exp["resetExpected = 1, CRC<br/>then send on resetRequest"]
    Exp --> Dead(["System resets: the process ends"])
    Dead -. "restart" .-> Boot
    Rq -- "no" --> Fin["finishTest: last test of the line?<br/>run name_emg_cleanup, unload"]
    Fin --> More{"Next line readable,<br/>and more lines?"}
    More -- "error" --> Fail
    More -- "no more" --> End
    More -- "yes" --> Stop2{"STOP requested?"}
    Stop2 -- "yes" --> End
    Stop2 -- "no" --> Wait(["WAITING: WAIT_BETWEEN_TESTS_SEC ticks"])
    Wait --> Run

    Fail --> End
    Fail2 --> End
    Fail3 --> End
    End["endRun: unload suite, runInProgress = 0,<br/>RunFinished"] --> Done(["FINISHED"])
    Done --> Go
```

Reading the flow across a reset: the test that asked for the reset is already behind the position, so the restart
resumes at the following test. `runInProgress` is still set, so the first run of the new boot reports
`ResumedAfterReset`, and whether `resetExpected` was set decides if that is an error. Nothing about a suite survives a
reset: it is loaded again, and its cleanup function did not run for the test that was interrupted.

## 4. Writing a suite

A suite is one source file built as a shared object named after the suite. It exports a registration function, and
optionally a cleanup function:

```cpp
#include <Svc/Emg/Emg.hpp>
#include <Svc/Emg/EmgSuite.hpp>

static void testOne(Svc::Emg& emg) {
    emg.verifyEvent(0x1234, nullptr, 0, 5000, __LINE__);
}

static const Svc::EmgTestCase tests[] = {
    {1, "REQ-1", "checks the thing", testOne},
};
static const Svc::EmgSuiteTable table = {Svc::EMG_SUITE_ABI_VERSION, tests, 1};

extern "C" const Svc::EmgSuiteTable* mysuite_emg_register() { return &table; }
extern "C" void mysuite_emg_cleanup() {}   // optional
```

The control file then names the suite, `mysuite all` or `mysuite 1-3,5`. The table is checked when the suite is
loaded: the layout version, a test count of 1 to `EmgCfg::MAX_TESTS_PER_SUITE`, test numbers of 1 or more that are not
repeated, and non-null functions and text. A suite that fails any of these is refused with `SuiteLoadFailed`.

What a test can call:

| Call | Does |
|---|---|
| `verifyEventArgs(id, timeoutMs, line, args...)` | waits for an event with that id whose leading arguments equal `args`, serialized as the event serializes them |
| `verifyEvent(id, expected, size, timeoutMs, line)` | the same with the argument bytes given raw, or `nullptr, 0` for any arguments |
| `verifyEventAbsent(id, timeoutMs, line)` | passes if no event with that id arrives in the time |
| `countEvents(id)`, `clearEvents()` | count, or discard, the recorded events |
| `verifyTlm<T>(id, value, timeoutMs, line)` | waits for a channel to equal a value |
| `verifyTlmMasked<T>`, `verifyTlmNear<T>` | the same with a bit mask, or within a tolerance |
| `getTlm<T>(id, value, line)` | reads a channel once |
| `verifyTlmSeen<T>(id, value, timeoutMs, line)` | waits for the telemetry tap to have seen a value, even if replaced since |
| `sendCmd(opcode, expected, timeoutMs, line, args...)` | sends a command and checks its response |
| `verifyDpExists(id, notBefore, timeoutMs, line)`, `verifyDpAbsent(...)` | waits for a data product file, or checks none appears (section 6) |
| `dpExpectPriority`, `dpExpectTime`, `dpExpectDataSize` | check the header of the open product |
| `dpExpect<T>(value, line)`, `dpExpectNear<T>`, `dpExpectString`, `dpExpectBytes` | check the next value in the product's data |
| `dpSkip(n, line)`, `dpEnd(line)`, `dpCheckWhole(line)`, `dpClose()` | pass over bytes, finish and check the hash, check only the hash, or close the product |
| `dpNow()` | the time to give as `notBefore` |
| `logLine(text)` | adds a line to the run log (section 7); not a check |
| `expectTrue(cond, line)`, `expectFalse(cond, line)` | a check on a condition the test worked out itself |
| `wait(ms)` | lets time pass; not a check |
| `addErrors(n)` | counts failures the test found itself |
| `stop()` | ends the run after the calling test finishes, as the STOP command does |
| `setResetExpected(bool)`, `requestReset(line)` | declare, or cause, a reset |

`EMG_EXPECT_TRUE(emg, cond)`, `EMG_EXPECT_FALSE`, `EMG_VERIFY_EVENT`, `EMG_VERIFY_EVENT_ARGS`, `EMG_VERIFY_EVENT_ABSENT`,
`EMG_VERIFY_TLM(emg, type, ...)`, `EMG_VERIFY_DP_EXISTS`, `EMG_VERIFY_DP_ABSENT`, `EMG_DP_EXPECT(emg, type, value)`,
`EMG_DP_END` and `EMG_SEND_CMD` each expand to the call above with `__LINE__` filled in. They are
macros only for the line number. `EMG_SEND_CMD(emg, opcode, expected, timeoutMs, args...)` expands to `sendCmdAt`, which
takes the line first, so a command with no arguments needs no trailing comma.

Each verifying call counts as one check and reports a failure with `CheckFailed`. A test passes if and only if none of
its checks failed. The event history and the telemetry tap's samples are both cleared before and after each test, so a
test sees only what happened during it. The one exception: after a reset, the FATALs that were saved before it are put
back in the event history (section 3.5), and the first test of the resumed run keeps them so it can verify them.

### 4.1 Reaching a component's private members

A C++ component keeps its state private, and a suite is a separate object file loaded while the system runs, so a suite
needs a way in that does not change the component.

C++ access control is checked when a file is compiled, not when it is loaded. A suite compiled with the component's
header is therefore allowed to touch a private member if the component's class names the suite's class as a `friend`.
The friend class does not have to exist anywhere the component is built, only in the suite that wants access:

```cpp
// EmgDemo.hpp, in the component. This names a class; it does not define one.
class EmgDemo final : public EmgDemoComponentBase {
  private:
    friend class EmgDemoSuiteAccess;     // must be in the component's namespace
    U32 m_counter;
};
```

```cpp
// demoSuite.cpp, in the suite. Defines the class the component named.
namespace EmgTest {
class EmgDemoSuiteAccess {
  public:
    static U32 counter(const EmgDemo& c) { return c.m_counter; }
    static void forceCounter(EmgDemo& c, U32 value) { c.m_counter = value; }
};
}  // namespace EmgTest
```

The suite then calls `EmgDemoSuiteAccess::counter(demo)`, where `demo` is the running instance, declared `extern` in
the suite.

Points to know:

- **Name and namespace must agree.** The `friend class` line and the suite's class must be the same name in the same
  namespace, or the suite defines a different class that has no access, and the compiler refuses the access.
- **A component with no suite compiles as before.** Naming a class that is never defined is allowed, so the line costs
  nothing in a build that has no suite, including a flight build.
- **The helper class has full access.** Its member functions can read and write private data and call private
  functions. The suite's own test functions are not friends: they reach the component only through what the helper
  class exposes, so the helper is the list of what a suite may touch.
- **The layouts must match.** The suite and the running component are built from the same header. A suite built
  against an older header reads the wrong bytes with no error, so rebuild suites whenever the component changes.
- **Not wanted in flight.** The friend line is an opening in the component, so a project may keep it behind a build
  option and leave it out of a flight build, which then has no suites either.
- **Alternatives tried.** `-fno-access-control`, `#define private public`, and a pointer to a private member all give
  access too. They change the compiler's rules for a whole file or rely on an ISO C++ loophole, so the friend class,
  which names exactly who may look and can be removed to prove nothing else does, was chosen.

The example in `emg-test` (`EmgDemo.hpp`, `demoSuite.cpp` test 8) checks that the compiler enforces it: remove the friend
line from the component and the suite stops compiling.

## 5. VxWorks loader

`EmgVxWorksSuiteLoader` is the second `EmgSuiteLoader`. It differs from the POSIX loader in three ways that a suite
author should know:

- A suite is a plain relocatable object, `<suite>.o`, not a shared object. VxWorks links it as it loads it.
- Loaded symbols go into the **system** symbol table, which is global. Two loaded objects that define the same symbol
  name collide, and a function's name tells the loader which suite it belongs to only by convention, so a suite's
  functions must be named `<suite>_...`. `<suite>_emg_register` and `<suite>_emg_cleanup` follow it.
- VxWorks unloads a module by the name of its object file and its directory, not by a handle. The loader keeps both
  for each loaded suite in a small fixed set of slots, and the handle it returns points at a slot.

The loader's decisions do not depend on VxWorks, so they are separated from the calls. `EmgVxWorksApi` is an interface
of the five calls the loader makes (open, close, load a module, find a function, unload a module). The loader uses it
and is tested on any host against a fake that records the order of the calls and fails on request. The one class that
makes the real calls, in `EmgVxWorksApiImpl.cpp`, is compiled only when `CMAKE_SYSTEM_NAME` is `VxWorks`.

**What has not been checked.** `EmgVxWorksApiImpl.cpp` has never been compiled or run, because there is no VxWorks
toolchain on the machine where it was written. Its calls follow the module loading the earlier test harness did on
VxWorks: `open`, `loadModule` with all symbols, `close`, `symFindByNameAndType` against the system symbol table, and
`unldByNameAndPath`. The signatures, the `sysSymTbl` name and the headers must be checked against the VxWorks version
in use before it is relied on. Nothing else in the loader needs VxWorks to be checked.

The runtime pairing is also unchecked: a suite built for VxWorks must call `Svc::Emg`, and how the deployment exports
that to loaded modules is a link-time matter that depends on how the deployment image is built.

## 6. Data product checks

A deployment writes a data product as one file, `<directory>/Dp_<id>_<seconds>_<microseconds>.fdp`, holding a header, a
hash of the header, the data, and a hash of the data (`Fw::DpContainer`). A test checks a product by reading that file.

**Why the directory and not `Svc::DpCatalog`.** `DpCatalog` has no port or command that answers whether a product
exists, and its catalog is private. Looking in the directory needs nothing from it. The cost is that the state of a
product (untransmitted, transmitted) is not visible to EMG.

**Why there is no "closed or open" check.** `DpWriter` creates a file and writes the whole product in one call. A
product is not left open on disk, and a product still being filled is held in the producer's memory. Nothing observable
remains to check, so EMG has no such check.

**Memory.** EMG never holds a product. `open` reads the header into a small buffer, checks it with `Fw::DpContainer`
and the file size, and reads the stored hash of the data from the end of the file. The data is then read a chunk of
`EmgCfg::DP_CHUNK_BYTES` at a time as the test steps through it, each chunk going into a running hash. Product size is
limited by `EmgCfg::MAX_DP_BYTES`, which bounds how long a test can spend reading one, not memory. No framework
constant caps a product. The producer's buffer does, and in the default deployment that is
`DataProductsConfig::BuffMgr::dpBufferStoreSize`, 10000 bytes. EMG does not assume it.

**When damage is found.** The hash of the data covers every byte, so it can be checked only when every byte has been
read. A test that stops reading early has not shown the rest of the product is undamaged. `dpEnd` requires that every
byte was read or skipped and then checks the hash. `dpCheckWhole` reads the whole data section for the hash alone.

**Using it.**

```cpp
const Fw::Time start = emg.dpNow();                  // take the time before the producer is told to write
// ... send the command that makes the product ...
EMG_VERIFY_DP_EXISTS(emg, 0x04000100, start, 3000);   // waits up to 3 s for the file
emg.dpExpectPriority(7, __LINE__);
EMG_DP_EXPECT(emg, U32, 300);                         // values in order, as the producer serialized them
emg.dpExpectString("hello", __LINE__);                // a length (FwSizeStoreType), then the characters
EMG_DP_END(emg);                                      // all bytes read or skipped, and the hash is good
```

A record in a product begins with its id, which the generated code writes as the producing component's base id plus
the record's id, so a test checks `baseId + recordId` and not the bare record id. A product's id in its file name is
likewise the component's base id plus its container id. File names are written by `DP_FILENAME_FORMAT`, which pads each
field to at least 8 digits and does not cut a longer one, so a real id or a time in seconds is 9 or 10 digits. EMG reads
the name's fields to the width of their types, taken from `FwDpIdType` and `U32`.

`dpSkip(n)` passes over bytes that still count toward the hash. `dpExpectNear<T>(value, tolerance)` compares a
floating-point value. `verifyDpAbsent` passes only if no matching product appears over the whole window.

**Limits.**

- The time of a product is its producer's time, so `notBefore` should come from `dpNow()`, which reads EMG's time port.
- A product appears after `DpWriter` runs, not when the producer sends it. A test waits with the timeout, as event
  checks do.
- A reader steps through the data by naming each type, as the telemetry checks do. The format carries no record length,
  so EMG cannot walk a product by itself, and cannot tell types of one size apart.
- A read and the directory scan are file system work in the test's thread. A slow flash makes a large product slow.
- Only one product is open at a time. Opening another, or any failure, closes it.

## 7. Run log

When enabled, EMG writes a plain text log of the run. It is a record for a person to read, and the events and telemetry
remain the record of truth: each line is written next to the event it describes, so the two do not disagree.

- **File.** `<directory>/emg_<seconds>.log`, where seconds is the time the run began, and the directory is the one given
  to `configureLog()`. EMG creates the last directory of that path when a run starts, and not the ones above it, so
  the parent must exist. Each line is `<seconds>.<microseconds> <text>` and is flushed as it is
  written, so a test that resets the system does not lose the lines before it.
- **Reset.** The name and the on/off setting are in persistent state. A run that resumes after a reset opens the same
  file for appending. A run that begins afresh gets a new name. If the clock reads the same second, or reads zero as it
  does before it is set, two runs share a file.
- **Detail.** `SET_VERBOSITY` sets it. Level 0 holds run, suite and test results and the reasons a run could not go on.
  Level 1 adds each test start, each failed check and each failed data product check. Level 2 adds passed checks.
  `logLine` writes at every level.
- **Bounds.** A line is at most `EmgCfg::MAX_LOG_LINE` bytes, and a longer one is cut and ends in `...`. A file is held
  to `EmgCfg::MAX_LOG_BYTES` so a suite that logs without end cannot fill a small file system. At the limit, one line
  says the log is full and later lines are dropped.
- **Failure.** A log is never allowed to stop a test. If it cannot be made, opened or written, EMG emits `LogFileFailed`
  and the run goes on without it. A failed write closes the log until the next run.
- **A suite's lines.** `emg.logLine(text)` adds text. It is never a format, so text from a test cannot be a format
  string. EMG's own lines are built from fixed formats.
- **Not provided.** Console output, and a CSV or the earlier harness's file layout.

## 8. Known limitations

Not provided in this version:

- Event counts by severity: severity is not in the event packet. Counting by id is provided instead.
- Telling telemetry types of the same size apart. A value is read as `T` when its serialized size is `sizeof(T)`, so a
  `U32`, an `I32` and an `F32` channel cannot be distinguished by EMG.
- Verifying telemetry values longer than `EmgCfg::MAX_TLM_SAMPLE_BYTES` through the telemetry tap; such samples are
  recorded as truncated and never match.
- Data product state (untransmitted, transmitted), and whether a product is still open: see section 6.
- Console output. The run log is a file (section 7).
- What resets the system. `resetRequest` is a port that a deployment connects to the platform's reset.
- Loading a relocatable `.o` through the POSIX loader; suites there are shared objects.
- Verification so far. The unit tests (305, one skipped on macOS) pass on macOS (Clang). They were last run on Linux aarch64
  (GCC, in Docker) before the lock changes of section 3.2.1, with 294 tests, and have not been run on Linux since. Linux GCC runs the log write-failure test, which writes to `/dev/full`; macOS skips it. The
  control file test for an unreadable file skips when run as root, as in Docker. The integration tests (9) pass on
  macOS and on Linux aarch64, where `demoSuite.so` is loaded with `dlopen` and the demo's data products and run log
  are checked end to end. They also pass on Linux x86_64 (GCC, Docker under emulation on Apple Silicon): 9 of 9.
- Reset and resume. The `emg-test` deployment maps EMG's state to a file and connects `resetRequest` to a demo component
  that ends the process; `run-reset-native.sh` starts it again. On macOS, a suite whose second test requests a reset
  resumes at the third, reports `ResumedAfterReset` as expected, and finishes with no error. The same passes on Linux
  aarch64 and x86_64 (GCC, Docker).
- The VxWorks calls (section 5) have not been compiled. They were checked by reading against calls in earlier VxWorks
  flight code that does the same: open, `loadModule` with all symbols, close, `unldByNameAndPath`, and
  `symFindByNameAndType` on the system symbol table for a text symbol. Their arguments, types and error tests agree.
- Coverage. Lines are 97.6% and functions 98.3% on Linux GCC, and branches are 87.6%, below the 95% target. Clang on
  macOS counts branches differently and reports 54.9%, so the figure to use is GCC's. The branches not taken have not
  been itemised.
