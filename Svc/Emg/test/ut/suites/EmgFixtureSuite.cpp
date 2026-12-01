// ======================================================================
// \title  EmgFixtureSuite.cpp
// \brief  A suite built as a shared object, loaded by the Svc::Emg unit tests
//
// Several suite names are served from this one source, selected at build time by FIXTURE_SUITE, so the tests can
// load a suite under different names. Each build exports <FIXTURE_SUITE>_emg_register.
// ======================================================================

#include <Svc/Emg/Emg.hpp>
#include <Svc/Emg/EmgSuite.hpp>

#ifndef FIXTURE_SUITE
#error "FIXTURE_SUITE must name the suite this object exports"
#endif

#define EMG_CAT2(a, b) a##b
#define EMG_CAT(a, b) EMG_CAT2(a, b)

namespace {

//! The number of times each test ran, read back by the unit tests through the exported counters
unsigned int g_ran[3] = {0, 0, 0};
unsigned int g_cleanups = 0;

//! Passes after a short real wait, so a test is still running when a unit test sends STOP during it
void testOne(Svc::Emg& emg) {
    g_ran[0]++;
    emg.verifyEventAbsent(0x7002, 60, __LINE__);
}

//! Passes without making a check
void testTwo(Svc::Emg& emg) {
    g_ran[1]++;
    (void)emg;
}

//! Fails once: no such event, and no wait
void testThree(Svc::Emg& emg) {
    g_ran[2]++;
    emg.verifyEvent(0x7FFF, nullptr, 0, 0, __LINE__);
}

const Svc::EmgTestCase g_tests[] = {
    {1, "REQ-FIX-1", "first fixture test", testOne},
    {2, "REQ-FIX-2", "second fixture test", testTwo},
    {3, "None", "third fixture test", testThree},
};

const Svc::EmgSuiteTable g_table = {Svc::EMG_SUITE_ABI_VERSION, g_tests, 3};

}  // namespace

extern "C" {

const Svc::EmgSuiteTable* EMG_CAT(FIXTURE_SUITE, _emg_register)() {
    return &g_table;
}

#ifdef FIXTURE_HAS_CLEANUP
void EMG_CAT(FIXTURE_SUITE, _emg_cleanup)() {
    g_cleanups++;
}
#endif

unsigned int EMG_CAT(FIXTURE_SUITE, _ran)(unsigned int index) {
    return (index < 3) ? g_ran[index] : 0;
}

unsigned int EMG_CAT(FIXTURE_SUITE, _cleanups)() {
    return g_cleanups;
}

}  // extern "C"
