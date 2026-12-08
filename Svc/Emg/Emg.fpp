module Svc {

    @ Onboard integration-test harness. Loads test suites from object files at
    @ run time and runs them. Tests verify events and telemetry, send
    @ commands, and account for expected resets. State needed to resume after
    @ a warm reset lives in memory from an Fw::MemAllocator.
    active component Emg {

        @ Category of a failed check
        enum CheckCategory : U8 {
            EXPECT    @< expectTrue / expectFalse failed
            EVENT     @< event verification failed
            TELEMETRY @< telemetry verification failed
            COMMAND   @< command was not sent or did not respond as expected
            EXTERNAL  @< error count added by the test itself
            RESET     @< unexpected reset detected
            INTERNAL  @< EMG internal error
            DATA_PRODUCT @< a data product was missing, invalid, or did not hold the expected values
        }

        @ State of the test runner
        enum RunnerState : U8 {
            IDLE      @< no run in progress
            WAITING   @< counting down between tests
            RUNNING   @< a test is executing
            FINISHED  @< last run completed or was stopped
        }

        @ Why a suite object file could not be used
        enum SuiteLoadError : U8 {
            FILE_NOT_FOUND   @< the object file does not exist in the suite directory
            LOAD_FAILED      @< the platform loader rejected the file
            NO_REGISTER_FN   @< the file has no registration function
            REGISTER_FAILED  @< the registration function returned no tests
            NOT_SUPPORTED    @< no loader is available on this platform
        }

        @ Why a data product could not be used
        enum DpProblem : U8 {
            NOT_FOUND        @< no product with that id and time in the directory
            TOO_MANY_FILES   @< the directory holds more files than EMG will examine
            DIRECTORY_ERROR  @< the directory could not be read
            OPEN_FAILED      @< the file could not be opened
            SHORT_FILE       @< the file is shorter or longer than its header says
            TOO_LARGE        @< the product is larger than the configured limit
            BAD_HEADER_HASH  @< the hash of the header is wrong
            BAD_HEADER       @< the header is not that of a data product
            NAME_MISMATCH    @< the file name and the header disagree
            BAD_DATA_HASH    @< the hash of the data is wrong
            PAST_END         @< a read went past the end of the data
            READ_FAILED      @< reading the file failed
            VALUE_MISMATCH   @< a value in the product was not the one expected
            NOT_CONSUMED     @< the test ended with data left unread
            NOT_CONFIGURED   @< no data product directory was given
        }

        @ Why a command could not be sent by a test
        enum CommandSendError : U8 {
            NOT_CONNECTED  @< the cmdOut port is not connected
            TOO_LARGE      @< the command does not fit in a packet
        }

        @ Why the test control file could not be used
        enum ControlFileError : U8 {
            NOT_FOUND    @< the file does not exist
            OPEN_FAILED  @< the file could not be opened
            BAD_LINE     @< a line could not be parsed
            NO_TESTS     @< the file names no tests to run
            TOO_LONG     @< a line or the file exceeds the configured limits
        }

        @ Why the run log could not be used
        enum LogProblem : U8 {
            NOT_CONFIGURED   @< logging is enabled but configureLog() was never called
            PATH_TOO_LONG    @< the log directory and file name do not fit in a path
            DIRECTORY_FAILED @< the log directory could not be created
            OPEN_FAILED      @< the log file could not be opened
            WRITE_FAILED     @< a write failed; the log is closed until the next run
            FULL             @< the log reached its size limit; later lines are dropped
        }

        # ----------------------------------------------------------------------
        # Ports
        # ----------------------------------------------------------------------

        @ Rate group tick, 1 Hz. Ticks arriving while a test runs wait in the queue and run after it; they are dropped only when the queue is full
        async input port schedIn: Svc.Sched drop

        @ Event packets from a Svc.ComSplitter on the EventManager PktSend stream
        sync input port eventPktIn: Fw.Com

        @ Optional telemetry tap, recorded as the last value seen per channel
        sync input port tlmTapIn: Fw.Tlm

        @ Forwarding output for the telemetry tap
        output port tlmTapOut: Fw.Tlm

        @ Reads the current value of a channel, connected to TlmChan.TlmGet
        output port tlmGet: Fw.TlmGet

        @ Commands sent by tests, connected to CmdDispatcher.seqCmdBuff
        output port cmdOut: Fw.Com

        @ Responses to commands sent by tests. Sync so a test blocked in the
        @ schedIn handler can still observe its response
        sync input port cmdResponseIn: Fw.CmdResponse

        @ Optional FATAL announcement pass-through. EMG saves the id in
        @ recoverable memory, then forwards it
        sync input port fatalIn: Svc.FatalEvent

        @ Forwarding output for fatalIn
        output port fatalOut: Svc.FatalEvent

        @ Optional request to reset the system. The platform decides how
        output port resetRequest: Fw.Signal

        @ Ping input port
        async input port pingIn: Svc.Ping drop

        @ Ping output port
        output port pingOut: Svc.Ping

        import Fw.Command
        import Fw.Event
        import Fw.Channel

        @ Port for getting the time
        time get port timeCaller

        # ----------------------------------------------------------------------
        # Commands
        # ----------------------------------------------------------------------

        @ Read the test control file and start running tests
        async command START opcode 0x00 hook

        @ Stop after the current test finishes. Sync so it takes effect while
        @ a test is running
        sync command STOP opcode 0x01

        @ Set the suite line and test number the next run starts at. A suite line
        @ of zero is treated as 1. A test number of zero means the first test the
        @ line names
        async command SET_START_POINT(
            suiteLine: U32  @< 1-based non-comment line in the control file
            testNum: U32    @< test number within that suite, 0 for the first test the line names
        ) opcode 0x02 hook

        @ Set how much detail the run log holds: 0 run and test results, 1 adds failed checks and test starts, 2 adds passed checks
        async command SET_VERBOSITY(
            level: U8  @< verbosity level
        ) opcode 0x03 hook

        @ Set whether EMG starts by itself when the control file exists
        async command SET_AUTO_START(
            enable: Fw.Enabled  @< ENABLED to auto-start
        ) opcode 0x04 hook

        @ Set whether EMG writes a log file for each run
        async command SET_LOG_ENABLED(
            enable: Fw.Enabled  @< ENABLED to write the log
        ) opcode 0x05 hook

        # ----------------------------------------------------------------------
        # Events
        # ----------------------------------------------------------------------

        @ A run started
        event RunStarted(
            suiteLine: U32  @< control file line the run starts at
            testNum: U32    @< test number the run starts at; 0 means the first test of the suite
        ) severity activity high id 0x00 format "EMG run started at suite line {} test {}"

        @ A suite was loaded and its tests are about to run
        event SuiteStarted(
            name: string size 64  @< suite name
            suiteLine: U32        @< control file line of the suite
            numTests: U32         @< tests the suite registers
        ) severity activity high id 0x1A format "EMG suite {} (line {}) loaded with {} tests"

        @ A suite's last test finished and it was unloaded
        event SuiteResult(
            name: string size 64  @< suite name
            tests: U32            @< tests of the suite that ran in this run
            failed: U32           @< of those, tests that failed
        ) severity activity high id 0x1B format "EMG suite {} finished: {} tests run, {} failed"

        @ A test started
        event TestStarted(
            suiteLine: U32  @< control file line of the suite
            testNum: U32    @< test number
        ) severity activity low id 0x01 format "EMG suite line {} test {} started"

        @ A test finished
        event TestPassed(
            suiteLine: U32  @< control file line of the suite
            testNum: U32    @< test number
            checks: U32     @< checks executed
        ) severity activity low id 0x02 format "EMG suite line {} test {} passed ({} checks)"

        @ A test finished with errors
        event TestFailed(
            suiteLine: U32  @< control file line of the suite
            testNum: U32    @< test number
            checks: U32     @< checks executed
            errors: U32     @< checks that failed
        ) severity warning high id 0x03 format "EMG suite line {} test {} failed ({} checks, {} errors)"

        @ A check failed
        event CheckFailed(
            category: CheckCategory  @< kind of check
            checkedId: U32                  @< event id, channel id, or opcode checked
            line: U32                @< source line of the check
        ) severity warning low id 0x04 format "EMG {} check on id 0x{x} failed at line {}" \
            throttle 20

        @ All tests in the control file finished, or EMG was stopped
        event RunFinished(
            tests: U32   @< tests executed
            errors: U32  @< total errors
            stopped: bool  @< true if STOP ended the run
        ) severity activity high id 0x05 format "EMG run finished: {} tests, {} errors, stopped {}"

        @ The test control file could not be used
        event ControlFileFailed(
            reason: ControlFileError  @< why
            line: U32                 @< line number, 0 if not applicable
            duringRun: bool           @< true if found while a run was under way, false if START refused to begin one
        ) severity warning high id 0x06 format "EMG control file error {} at line {}, during run: {}"

        @ A suite named in the control file could not be loaded
        event SuiteLoadFailed(
            name: string size 64      @< suite name
            reason: SuiteLoadError    @< why it could not be used
        ) severity warning high id 0x07 format "EMG suite {} could not be loaded: {}"

        @ START was refused because configureRunner() was never called
        event RunnerNotConfigured() severity warning high id 0x15 \
            format "EMG cannot run: the runner has no control file, suite directory or loader"

        @ A check on a data product failed
        event DpCheckFailed(
            productId: U32       @< id of the product
            problem: DpProblem   @< what was wrong
            offset: U32          @< byte offset into the data where it happened, 0 if not applicable
        ) severity warning low id 0x1C \
            format "EMG data product 0x{x} check failed: {} at data offset {}" throttle 20

        @ A command sent by a test was answered, but not as the test expected
        event CommandResponseUnexpected(
            opCode: U32                  @< opcode of the command
            expected: Fw.CmdResponse     @< response the test expected
            actual: Fw.CmdResponse       @< response that arrived
        ) severity warning low id 0x16 \
            format "EMG command 0x{x} expected {}, answered {}" throttle 20

        @ A command sent by a test was not answered in time
        event CommandTimedOut(
            opCode: U32      @< opcode of the command
            timeoutMs: U32   @< how long the test waited
        ) severity warning low id 0x17 \
            format "EMG command 0x{x} not answered within {} ms" throttle 20

        @ A command could not be sent by a test
        event CommandNotSent(
            opCode: U32                  @< opcode of the command
            reason: CommandSendError     @< why it was not sent
        ) severity warning low id 0x18 \
            format "EMG command 0x{x} not sent: {}" throttle 20

        @ The control file names a test that the suite does not have
        event TestNotInSuite(
            suiteLine: U32  @< control file line of the suite
            testNum: U32    @< test number that was not found
        ) severity warning high id 0x14 format "EMG suite line {} names test {}, which the suite does not have"

        @ The run resumed after a reset
        event ResumedAfterReset(
            expected: bool  @< true if a test had declared the reset
        ) severity activity high id 0x08 format "EMG resumed after reset, expected {}"

        @ An unexpected reset was detected
        event UnexpectedReset() severity warning high id 0x09 format "EMG detected an unexpected reset"

        @ Persistent state was not valid and was initialized
        event PersistentStateInitialized(
            recoverable: bool  @< allocator reported the memory as recoverable
        ) severity activity high id 0x0A format "EMG initialized persistent state, recoverable {}"

        @ A FATAL event id saved before a reset
        event SavedFatal(
            eventId: U32  @< event id
        ) severity warning high id 0x0B format "EMG saved FATAL event 0x{x}"

        @ The event history filled and was cleared
        event EventHistoryCleared(
            count: U32  @< events discarded
        ) severity warning low id 0x0C format "EMG event history full, {} events discarded" throttle 5

        @ An event packet could not be decoded
        event EventPacketDropped() severity warning low id 0x0D \
            format "EMG dropped an undecodable event packet" throttle 5

        @ A command was rejected because of the current run state
        event CommandIgnored(
            opCode: U32               @< opcode of the command that was refused
            runnerState: RunnerState  @< state that made it invalid
        ) severity warning low id 0x0E format "EMG command 0x{x} ignored in state {}"

        @ An asynchronous command was refused because EMG's message queue was full. It was answered EXECUTION_ERROR
        event CommandQueueFull(
            opCode: U32  @< opcode of the command
        ) severity warning low id 0x1F format "EMG queue full, command 0x{x} refused" throttle 5

        @ The STOP command was accepted
        event StopRequested(
            runnerState: RunnerState  @< runner state when STOP arrived
        ) severity activity high id 0x10 format "EMG stop requested in state {}"

        @ The SET_START_POINT command set the start point
        event StartPointSet(
            suiteLine: U32  @< suite line now in effect
            testNum: U32    @< test number now in effect
        ) severity activity high id 0x11 format "EMG start point set to suite line {} test {}"

        @ The SET_VERBOSITY command set the verbosity
        event VerbositySet(
            level: U8  @< verbosity now in effect
        ) severity activity low id 0x12 format "EMG verbosity set to {}"

        @ The run log could not be opened or written. The run continues without it
        event LogFileFailed(
            problem: LogProblem  @< what went wrong
        ) severity warning low id 0x1D format "EMG run log failed: {}" throttle 5

        @ The SET_LOG_ENABLED command set the log flag
        event LogEnabledSet(
            enable: Fw.Enabled  @< log setting now in effect
        ) severity activity high id 0x1E format "EMG run log set to {}"

        @ The SET_AUTO_START command set the auto-start flag
        event AutoStartSet(
            enable: Fw.Enabled  @< auto-start setting now in effect
        ) severity activity high id 0x13 format "EMG auto-start set to {}"

        @ A test asked for the system to be reset
        event ResetRequested() severity activity high id 0x19 format "EMG requested a system reset"

        @ The reset request output is not connected
        event ResetNotConnected() severity warning high id 0x0F \
            format "EMG reset requested but resetRequest is not connected"

        # ----------------------------------------------------------------------
        # Telemetry
        # ----------------------------------------------------------------------

        @ Runner state
        telemetry State: RunnerState id 0x00 update on change

        @ Name of the suite being run
        telemetry CurrentSuite: string size 64 id 0x09 update on change

        @ Control file line of the current or next suite
        telemetry CurrentSuiteLine: U32 id 0x01 update on change

        @ Current or next test number
        telemetry CurrentTest: U32 id 0x02 update on change

        @ Tests executed in the run
        telemetry TestsRun: U32 id 0x03

        @ Tests that passed in the run
        telemetry TestsPassed: U32 id 0x04

        @ Tests that failed in the run
        telemetry TestsFailed: U32 id 0x05

        @ Total failed checks in the run
        telemetry TotalErrors: U32 id 0x06

        @ Events currently in the history
        telemetry EventsRecorded: U32 id 0x07

        @ Times the history filled and was cleared
        telemetry EventHistoryOverflows: U32 id 0x08

    }

}
