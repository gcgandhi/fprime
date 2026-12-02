// ======================================================================
// \title  EmgModel.hpp
// \brief  A model of the runner, checked against the real component by random sequences of user actions
//
// The model keeps what a user can see of the runner: whether a run is under way, which test is next, how many tests
// have run, whether a stop is pending. Each rule does one action to the component and to the model, then checks the
// two agree. A bug that needs a particular order of START, STOP, ticks and start points is found by chance sequences
// that no hand-written test lists.
// ======================================================================

#ifndef Svc_EmgModel_HPP
#define Svc_EmgModel_HPP

#include <Fw/FPrimeBasicTypes.hpp>
#include "STest/Rule/Rule.hpp"
#include "Svc/Emg/test/ut/EmgTester.hpp"

namespace Svc {

//! What the model expects of the runner. The control file has two lines, fixtureA and fixtureB, each running its
//! tests 1 to 3, so the whole plan is six tests.
struct EmgModel {
    enum : U32 { LINES = 2, TESTS_PER_LINE = 3, TOTAL_TESTS = LINES * TESTS_PER_LINE };

    bool running;      //!< a run is under way: the component is RUNNING or WAITING
    bool waiting;      //!< between tests
    U32 waitLeft;      //!< ticks until the next test, when waiting
    U32 nextLine;      //!< test line of the next test; 0 when the plan is used up
    U32 nextTest;      //!< number of the next test within that line, 1 to TESTS_PER_LINE
    U32 testsRun;      //!< tests run in the current run
    bool stopPending;  //!< a stop was asked for and has not yet ended the run
    U32 runsStarted;   //!< runs begun, for the checks that need a run to have happened

    EmgModel();

    //! Move the position past the test that just ran
    void advance();
};

//! The state the rules act on: the component's tester, and the model
struct EmgRuleState {
    explicit EmgRuleState(EmgTester& testerToDrive) : tester(testerToDrive), model() {}

    EmgTester& tester;
    EmgModel model;
};

//! A rule that acts on EmgRuleState and then checks the component against the model
class EmgRule : public STest::Rule<EmgRuleState> {
  public:
    explicit EmgRule(const char* name) : STest::Rule<EmgRuleState>(name) {}

    //! Check that what the component shows agrees with the model; called after every action
    static void check(EmgRuleState& state);
};

}  // namespace Svc

#endif
