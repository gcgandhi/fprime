// ======================================================================
// \title  EmgSuite.hpp
// \brief  What a test suite exports so Svc::Emg can run it
//
// A suite is a separately built object (a shared object on Linux) that Svc::Emg loads at run time. The
// two functions below are looked up by name, so they are declared extern "C": a C++ name is mangled in a
// way that differs between compilers, and no loader checks a function's type.
//
//   extern "C" const Svc::EmgSuiteTable* <suite>_emg_register();     // required
//   extern "C" void <suite>_emg_cleanup();                           // optional
//
// A suite is written like this:
//
//   static void testOne(Svc::Emg& emg) { ... emg.verifyEvent(...); }
//   static const Svc::EmgTestCase tests[] = {{1, "REQ-1", "checks the thing", testOne}};
//   static const Svc::EmgSuiteTable table = {Svc::EMG_SUITE_ABI_VERSION, tests, 1};
//   extern "C" const Svc::EmgSuiteTable* mysuite_emg_register() { return &table; }
// ======================================================================

#ifndef Svc_EmgSuite_HPP
#define Svc_EmgSuite_HPP

#include <Fw/FPrimeBasicTypes.hpp>

namespace Svc {

class Emg;

//! Layout version of EmgSuiteTable and EmgTestCase
//!
//! A suite built against another version is refused, because reading it through the wrong layout would read
//! unrelated memory. Change it whenever either struct changes.
enum : U32 { EMG_SUITE_ABI_VERSION = 1U };

//! One test in a suite
struct EmgTestCase {
    U32 number;                 //!< test number, 1 or more, unique within the suite
    const char* requirement;    //!< requirement the test checks, or "None"
    const char* description;    //!< what the test does
    void (*function)(Emg&);     //!< the test; reports problems through the Emg it is given
};

//! A suite's table, returned by <suite>_emg_register
struct EmgSuiteTable {
    U32 abiVersion;             //!< EMG_SUITE_ABI_VERSION
    const EmgTestCase* tests;       //!< array of numTests tests
    U32 numTests;               //!< number of tests, 1 to EmgCfg::MAX_TESTS_PER_SUITE
};

//! Type of <suite>_emg_register
typedef const EmgSuiteTable* (*EmgRegisterFunction)();

//! Type of <suite>_emg_cleanup
typedef void (*EmgCleanupFunction)();

}  // namespace Svc

#endif
