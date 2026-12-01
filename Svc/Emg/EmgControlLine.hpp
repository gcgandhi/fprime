// ======================================================================
// \title  EmgControlLine.hpp
// \brief  Parser for one line of the test control file
//
// A line is "<suite> <tests>", where <tests> is "all" or a comma-separated list of test numbers and ranges:
//
//     cmdDisp all
//     files 1-3,5
//
// Lines starting with '#' and blank lines are not tests and are skipped by the caller.
// ======================================================================

#ifndef Svc_EmgControlLine_HPP
#define Svc_EmgControlLine_HPP

#include <Fw/FPrimeBasicTypes.hpp>
#include <config/FppConstantsAc.hpp>

namespace Svc {

//! Result of parsing a control line
enum class EmgControlLineStatus : U8 {
    OK,               //!< parsed
    BAD_SYNTAX,       //!< not "<suite> <tests>", or a list that is not numbers and ranges
    NAME_TOO_LONG,    //!< the suite name is longer than EmgCfg::MAX_SUITE_NAME_LEN - 1
    BAD_RANGE,        //!< a range runs backward, or a test number is 0
    DUPLICATE,        //!< a test number is listed twice; the position is kept as a number, so it must be unique
    TOO_MANY_TESTS    //!< more than EmgCfg::MAX_TESTS_PER_SUITE tests
};

//! A parsed control line
struct EmgControlLine {
    char suite[Svc::EmgCfg::MAX_SUITE_NAME_LEN];       //!< suite name
    bool all;                                          //!< run every test the suite registers
    FwSizeType numTests;                               //!< entries in tests; 0 when all is set
    U32 tests[Svc::EmgCfg::MAX_TESTS_PER_SUITE];       //!< test numbers, in the order listed

    EmgControlLine();
};

//! Parse one line
//!
//! \param line  the text of the line, with or without a trailing newline; need not be zero terminated
//! \param size  number of bytes in line
//! \param out   filled on OK; its contents are unspecified otherwise
EmgControlLineStatus emgParseControlLine(const char* line, FwSizeType size, EmgControlLine& out);

//! True if a line holds no test: it is empty, white space, or a comment
bool emgIsControlLineBlank(const char* line, FwSizeType size);

}  // namespace Svc

#endif
