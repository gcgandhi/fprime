// ======================================================================
// \title  EmgModel.cpp
// \brief  A model of the runner, checked against the real component by random sequences of user actions
// ======================================================================

#include "Svc/Emg/test/ut/EmgModel.hpp"
#include "STest/Pick/Pick.hpp"
#include "STest/Scenario/BoundedScenario.hpp"
#include "STest/Scenario/RandomScenario.hpp"

namespace Svc {

namespace {
constexpr U32 WAIT_TICKS = static_cast<U32>(Svc::EmgCfg::WAIT_BETWEEN_TESTS_SEC);
}

EmgModel::EmgModel()
    : running(false),
      waiting(false),
      waitLeft(0),
      nextLine(1),
      nextTest(1),
      testsRun(0),
      stopPending(false),
      runsStarted(0) {}

void EmgModel::advance() {
    if (this->nextTest < TESTS_PER_LINE) {
        this->nextTest++;
        return;
    }
    this->nextTest = 1;
    this->nextLine = (this->nextLine < LINES) ? (this->nextLine + 1U) : 0U;
}

void EmgRule::check(EmgRuleState& state) {
    EmgTester& tester = state.tester;
    const EmgModel& model = state.model;
    const Emg_RunnerState actual = tester.runnerState();
    if (model.running) {
        EXPECT_TRUE((actual == Emg_RunnerState::RUNNING) || (actual == Emg_RunnerState::WAITING))
            << "the model has a run under way";
        EXPECT_EQ(model.waiting, actual == Emg_RunnerState::WAITING);
    } else {
        EXPECT_TRUE((actual == Emg_RunnerState::IDLE) || (actual == Emg_RunnerState::FINISHED))
            << "the model has no run under way";
    }
    // The persisted position is the model's, whenever the plan is not used up
    EXPECT_EQ(model.nextLine, tester.persistent().nextSuiteLine);
    if (model.nextLine != 0U) {
        // NO_TEST means "the first test of the line", which is test 1
        const U32 stored = tester.persistent().nextTestNum;
        EXPECT_EQ(model.nextTest, (stored == EmgPersistentState::NO_TEST) ? 1U : stored);
    }
    EXPECT_EQ(model.testsRun, tester.persistent().testsRun);
    EXPECT_TRUE(tester.persistent().isIntact()) << "persistent state must always carry a valid CRC";
    EXPECT_TRUE(tester.persistent().isInRange());
}

// ----------------------------------------------------------------------
// Rules
// ----------------------------------------------------------------------

namespace {
constexpr FwIndexType INSTANCE = 0;
constexpr U32 CMD_SEQ = 0;
}  // namespace

//! START: begins a run when none is under way, and is refused otherwise
class StartRule final : public EmgRule {
  public:
    StartRule() : EmgRule("Start") {}
    bool precondition(const EmgRuleState& state) override { return true; }
    void action(EmgRuleState& state) override {
        EmgTester& t = state.tester;
        EmgModel& m = state.model;
        t.clearHistory();
        t.sendCmd_START(INSTANCE, CMD_SEQ);
        t.dispatch();
        if (m.running) {
            EXPECT_EQ(1U, t.cmdResponseHistory->size());
            EXPECT_EQ(Fw::CmdResponse::EXECUTION_ERROR, t.cmdResponseHistory->at(0).response);
        } else {
            EXPECT_EQ(Fw::CmdResponse::OK, t.cmdResponseHistory->at(0).response);
            if (m.nextLine == 0U) {
                // A finished run starts again from the top
                m.nextLine = 1;
                m.nextTest = 1;
            }
            // A run that begins fresh starts its counts at zero. Only a run resuming after a reset keeps them, and
            // this scenario has no resets.
            m.testsRun = 0;
            m.running = true;
            m.waiting = false;
            m.waitLeft = 0;
            m.stopPending = false;
            m.runsStarted++;
        }
        check(state);
    }
};

//! A tick: runs a test, or counts the wait down, or does nothing when idle
class TickRule final : public EmgRule {
  public:
    TickRule() : EmgRule("Tick") {}
    bool precondition(const EmgRuleState& state) override { return true; }
    void action(EmgRuleState& state) override {
        EmgTester& t = state.tester;
        EmgModel& m = state.model;
        t.tick();
        if (m.running) {
            if (m.waiting) {
                if (m.waitLeft > 0U) {
                    m.waitLeft--;
                }
                if (m.waitLeft > 0U) {
                    check(state);
                    return;
                }
                m.waiting = false;
            }
            if (m.stopPending) {
                m.running = false;
                m.stopPending = false;
            } else if ((m.nextLine == 0U) || (m.nextLine > EmgModel::LINES)) {
                // Nothing to run: the plan is used up, or SET_START_POINT named a line past its end
                m.running = false;
            } else {
                m.testsRun++;
                m.advance();
                if (m.nextLine == 0U) {
                    m.running = false;  // the last test ends the run at once
                } else if (m.stopPending) {
                    m.running = false;
                    m.stopPending = false;
                } else {
                    m.waiting = true;
                    m.waitLeft = WAIT_TICKS;
                }
            }
        }
        check(state);
    }
};

//! STOP: asks the run to end, and is accepted at any time
class StopRule final : public EmgRule {
  public:
    StopRule() : EmgRule("Stop") {}
    bool precondition(const EmgRuleState& state) override { return true; }
    void action(EmgRuleState& state) override {
        EmgTester& t = state.tester;
        EmgModel& m = state.model;
        t.clearHistory();
        t.sendCmd_STOP(INSTANCE, CMD_SEQ);
        EXPECT_EQ(Fw::CmdResponse::OK, t.cmdResponseHistory->at(0).response);
        // A stop before a run begins is cleared by the run, so it only counts while one is under way
        m.stopPending = m.running;
        check(state);
    }
};

//! SET_START_POINT: moves where the next run starts, and is refused while a run is under way
class StartPointRule final : public EmgRule {
  public:
    StartPointRule() : EmgRule("StartPoint") {}
    bool precondition(const EmgRuleState& state) override { return true; }
    void action(EmgRuleState& state) override {
        EmgTester& t = state.tester;
        EmgModel& m = state.model;
        const U32 line = STest::Pick::lowerUpper(0, EmgModel::LINES + 1U);
        const U32 test = STest::Pick::lowerUpper(0, EmgModel::TESTS_PER_LINE);
        t.clearHistory();
        t.sendCmd_SET_START_POINT(INSTANCE, CMD_SEQ, line, test);
        t.dispatch();
        if (m.running) {
            EXPECT_EQ(Fw::CmdResponse::EXECUTION_ERROR, t.cmdResponseHistory->at(0).response);
        } else {
            EXPECT_EQ(Fw::CmdResponse::OK, t.cmdResponseHistory->at(0).response);
            // Zero means 1, as the command documents. A line past the plan ends the run at once when it starts.
            m.nextLine = (line == 0U) ? 1U : line;
            m.nextTest = (test == 0U) ? 1U : test;
            if (m.nextLine > EmgModel::LINES) {
                m.nextLine = EmgModel::LINES + 1U;
            }
        }
        check(state);
    }
};

namespace {
StartRule startRule;
TickRule tickRule;
StopRule stopRule;
StartPointRule startPointRule;
}  // namespace

//! What this scenario does not reach: its actions run between ticks, never during a test, so a STOP that arrives while
//! a test is running is not generated here. Run.RunStopDuringTest covers that with a second thread. Resets, commands
//! sent by tests, and event and telemetry checks are also outside it.
void EmgTester::randomScenario(U32 maxSteps) {
    this->configureFresh();
    this->configureRunnerWith("fixtureA all\nfixtureB all\n");
    EmgRuleState state(*this);
    // Weighted toward ticks, since a run needs many of them to get anywhere
    STest::Rule<EmgRuleState>* rules[] = {&tickRule,  &tickRule, &tickRule,      &tickRule,
                                          &startRule, &stopRule, &startPointRule};
    STest::RandomScenario<EmgRuleState> scenario("EmgRandom", rules, sizeof(rules) / sizeof(rules[0]));
    STest::BoundedScenario<EmgRuleState> bounded("EmgBounded", scenario, maxSteps);
    const U32 steps = bounded.run(state);
    EXPECT_GT(steps, 0U);
}

}  // namespace Svc
