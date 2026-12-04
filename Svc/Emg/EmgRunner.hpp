// ======================================================================
// \title  EmgRunner.hpp
// \brief  Decides which test runs next, and loads and unloads suites
//
// The runner holds no component state and calls nothing on a port. It reads and advances the position kept in
// EmgPersistentState, reads the control file, and uses an EmgSuiteLoader, so every decision it makes can be
// tested without a component. Svc::Emg supplies the services it needs and reports what the runner returns.
// ======================================================================

#ifndef Svc_EmgRunner_HPP
#define Svc_EmgRunner_HPP

#include <Fw/FPrimeBasicTypes.hpp>
#include <Svc/Emg/EmgControlFile.hpp>
#include <Svc/Emg/EmgPersistentState.hpp>
#include <Svc/Emg/EmgSuite.hpp>
#include <Svc/Emg/EmgSuiteLoader.hpp>

namespace Svc {

//! What the runner found when asked for the next test
enum class EmgNextKind : U8 {
    TEST,           //!< a test is ready to run; test, suiteLine and testNumber are set
    MISSING_TEST,   //!< the position names a test the suite does not have; suiteLine and testNumber are set
    DONE,           //!< no tests remain
    CONTROL_ERROR,  //!< the control file could not be used; controlStatus and fileLine say why
    LOAD_ERROR      //!< a suite could not be loaded; problem says why
};

//! Why a suite could not be loaded, as the runner sees it
enum class EmgSuiteProblem : U8 {
    NONE,
    FILE_NOT_FOUND,   //!< no object file
    LOAD_FAILED,      //!< the loader refused it
    NO_REGISTER_FN,   //!< no <suite>_emg_register
    REGISTER_FAILED,  //!< the table is missing, has the wrong version, or lists no usable tests
    NOT_SUPPORTED     //!< no loader on this platform
};

//! The answer to "what runs next"
struct EmgNext {
    EmgNextKind kind;                             //!< what was found
    const EmgTestCase* test;                      //!< the test to run, valid for TEST while the suite stays loaded
    U32 suiteLine;                                //!< control file test line of the suite
    U32 testNumber;                               //!< number of the test
    EmgControlFileStatus controlStatus;           //!< for CONTROL_ERROR
    U32 fileLine;                                 //!< physical line in the control file, for CONTROL_ERROR
    EmgSuiteProblem problem;                      //!< for LOAD_ERROR
    char suite[Svc::EmgCfg::MAX_SUITE_NAME_LEN];  //!< suite name, for LOAD_ERROR and TEST

    EmgNext();
};

class EmgRunner {
  public:
    //! A runner that does nothing until configure() is called
    EmgRunner();

    //! \param controlFile  where the plan is read from; must outlive the runner
    //! \param loader       how suites are loaded; must outlive the runner
    //! \param directory    where suites are loaded from; copied
    //! \return false, leaving the runner unconfigured, if the directory does not fit
    bool configure(const EmgControlFile& controlFile, EmgSuiteLoader& loader, const char* directory);

    //! True once configure() has succeeded
    bool isConfigured() const;

    //! Unloads whatever is loaded
    ~EmgRunner();

    EmgRunner(const EmgRunner&) = delete;
    EmgRunner& operator=(const EmgRunner&) = delete;

    //! Decide the next test from the persisted position, loading its suite if needed
    //!
    //! This does not advance the position: call advance() after the test has been chosen to run, so a test that
    //! resets the system is not run again. For TEST and MISSING_TEST the suite stays loaded until finishTest();
    //! for DONE, CONTROL_ERROR and LOAD_ERROR nothing is left loaded.
    EmgNext next(const EmgPersistentState& state);

    //! Move the persisted position past the test next() chose, before that test runs
    //!
    //! Sets nextTestNum to the test after it in the same suite, or nextSuiteLine to the following line and
    //! nextTestNum to NO_TEST when it was the last. When there is no following line, nextSuiteLine becomes 0.
    //! The suite stays loaded, because the test about to run lives in it: call finishTest() after the test
    //! returns. The CRC is updated by the caller.
    //! \param fileLine  set to the physical control file line at fault when the result is not OK or NO_MORE_LINES
    //! \return OK if there is more to run, NO_MORE_LINES if the run is now over, or why the next line could not
    //!         be read, in which case the run is over too
    EmgControlFileStatus advance(EmgPersistentState& state, const EmgNext& chosen, U32& fileLine);

    //! Call after the test chosen by next() has returned; unloads the suite if that test was its last
    void finishTest();

    //! Call the suite's cleanup function if it has one, then unload it. Safe when nothing is loaded.
    void unloadSuite();

    //! True if a suite is loaded
    bool isLoaded() const;

    //! Number of tests the loaded suite registers; 0 when none is loaded
    U32 loadedNumTests() const;

    //! True if finishTest() will unload the suite, because the test just chosen was its last
    bool isLastTestOfSuite() const;

    //! Count of times a suite's cleanup function was called, for tests
    U32 cleanupsCalled() const;

  private:
    //! Load the suite named by the line and look up its table; sets problem on failure
    bool loadSuite(const EmgControlLine& line, EmgSuiteProblem& problem);

    //! The test numbers the line selects from the loaded suite, in the order they run
    //! \return number of entries written to order
    FwSizeType selectTests(const EmgControlLine& line, U32* order, FwSizeType capacity) const;

    //! The test with the given number in the loaded suite, or null
    const EmgTestCase* findTest(U32 number) const;

    const EmgControlFile* m_controlFile;  //!< null until configured
    EmgSuiteLoader* m_loader;             //!< null until configured
    char m_directory[Svc::EmgCfg::MAX_PATH_LEN];
    EmgLoadedSuite m_loaded;  //!< the suite in memory, if any
    char m_loadedName[Svc::EmgCfg::MAX_SUITE_NAME_LEN];
    bool m_unloadAfterTest;                         //!< the test chosen last is the last of its suite
    U32 m_order[Svc::EmgCfg::MAX_TESTS_PER_SUITE];  //!< test numbers of the current line, in run order
    FwSizeType m_orderCount;                        //!< entries in m_order
    const EmgSuiteTable* m_table;                   //!< the loaded suite's table
    EmgCleanupFunction m_cleanup;                   //!< the loaded suite's cleanup, or null
    U32 m_cleanups;
};

}  // namespace Svc

#endif
