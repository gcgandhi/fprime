// ======================================================================
// \title  EmgControlLine.cpp
// \brief  Parser for one line of the test control file
// ======================================================================

#include <Fw/Types/Assert.hpp>
#include <Svc/Emg/EmgControlLine.hpp>
#include <cstring>

namespace Svc {

namespace {

constexpr FwSizeType MAX_NAME = static_cast<FwSizeType>(Svc::EmgCfg::MAX_SUITE_NAME_LEN);
constexpr FwSizeType MAX_TESTS = static_cast<FwSizeType>(Svc::EmgCfg::MAX_TESTS_PER_SUITE);

bool isSpace(char c) {
    return (c == ' ') || (c == '\t') || (c == '\r') || (c == '\n');
}

bool isDigit(char c) {
    return (c >= '0') && (c <= '9');
}

//! A cursor over the line; every read is bounded by the size given at construction
class Cursor {
  public:
    Cursor(const char* text, FwSizeType size) : m_text(text), m_size(size), m_pos(0) {}

    bool atEnd() const { return this->m_pos >= this->m_size; }
    char peek() const { return this->atEnd() ? '\0' : this->m_text[this->m_pos]; }
    void advance() {
        if (!this->atEnd()) {
            this->m_pos++;
        }
    }
    void skipSpace() {
        while (!this->atEnd() && isSpace(this->peek())) {
            this->advance();
        }
    }
    //! Read a decimal number
    //! \return false if there is no digit, or the number does not fit in a U32
    bool readNumber(U32& value) {
        if (!isDigit(this->peek())) {
            return false;
        }
        U64 result = 0;
        while (isDigit(this->peek())) {
            result = (result * 10U) + static_cast<U64>(this->peek() - '0');
            if (result > 0xFFFFFFFFULL) {
                return false;
            }
            this->advance();
        }
        value = static_cast<U32>(result);
        return true;
    }
    FwSizeType position() const { return this->m_pos; }
    const char* at(FwSizeType position) const { return &this->m_text[position]; }

  private:
    const char* m_text;
    FwSizeType m_size;
    FwSizeType m_pos;
};

//! Add one test number
EmgControlLineStatus addTest(EmgControlLine& out, U32 number) {
    if (number == 0U) {
        return EmgControlLineStatus::BAD_RANGE;  // test numbers start at 1
    }
    if (out.numTests >= MAX_TESTS) {
        return EmgControlLineStatus::TOO_MANY_TESTS;
    }
    for (FwSizeType i = 0; i < out.numTests; i++) {
        if (out.tests[i] == number) {
            return EmgControlLineStatus::DUPLICATE;
        }
    }
    out.tests[out.numTests] = number;
    out.numTests++;
    return EmgControlLineStatus::OK;
}

}  // namespace

EmgControlLine::EmgControlLine() : suite(), all(false), numTests(0), tests() {}

bool emgIsControlLineBlank(const char* line, FwSizeType size) {
    FW_ASSERT((line != nullptr) || (size == 0));
    Cursor cursor(line, size);
    cursor.skipSpace();
    return cursor.atEnd() || (cursor.peek() == '#');
}

EmgControlLineStatus emgParseControlLine(const char* line, FwSizeType size, EmgControlLine& out) {
    FW_ASSERT((line != nullptr) || (size == 0));
    out = EmgControlLine();
    Cursor cursor(line, size);
    cursor.skipSpace();

    // Suite name: everything up to white space
    const FwSizeType nameStart = cursor.position();
    while (!cursor.atEnd() && !isSpace(cursor.peek())) {
        cursor.advance();
    }
    const FwSizeType nameLength = cursor.position() - nameStart;
    if (nameLength == 0) {
        return EmgControlLineStatus::BAD_SYNTAX;
    }
    if (nameLength >= MAX_NAME) {
        return EmgControlLineStatus::NAME_TOO_LONG;
    }
    (void)::memcpy(out.suite, cursor.at(nameStart), static_cast<size_t>(nameLength));
    out.suite[nameLength] = '\0';

    // A suite name becomes part of a file path, so it may not climb out of the suite directory
    for (FwSizeType i = 0; i < nameLength; i++) {
        if ((out.suite[i] == '/') || (out.suite[i] == '\\')) {
            return EmgControlLineStatus::BAD_SYNTAX;
        }
    }
    if ((::strcmp(out.suite, ".") == 0) || (::strcmp(out.suite, "..") == 0)) {
        return EmgControlLineStatus::BAD_SYNTAX;
    }

    cursor.skipSpace();
    if (cursor.atEnd()) {
        return EmgControlLineStatus::BAD_SYNTAX;  // no test list
    }

    // "all"
    const FwSizeType listStart = cursor.position();
    if ((cursor.peek() == 'a') || (cursor.peek() == 'A')) {
        FwSizeType length = 0;
        while (!cursor.atEnd() && !isSpace(cursor.peek())) {
            cursor.advance();
            length++;
        }
        const char* word = cursor.at(listStart);
        const bool isAll = (length == 3) && (word[0] == 'a' || word[0] == 'A') && (word[1] == 'l' || word[1] == 'L') &&
                           (word[2] == 'l' || word[2] == 'L');
        if (!isAll) {
            return EmgControlLineStatus::BAD_SYNTAX;
        }
        out.all = true;
    } else {
        // A list of numbers and ranges, with no spaces inside it. Each pass reads one item, so it ends within
        // MAX_TESTS + 1 passes: either a test is added or an error is returned.
        for (FwSizeType item = 0; item <= MAX_TESTS; item++) {
            U32 first = 0;
            if (!cursor.readNumber(first)) {
                return EmgControlLineStatus::BAD_SYNTAX;
            }
            if (cursor.peek() == '-') {
                cursor.advance();
                U32 last = 0;
                if (!cursor.readNumber(last)) {
                    return EmgControlLineStatus::BAD_SYNTAX;
                }
                if ((first == 0U) || (last < first)) {
                    return EmgControlLineStatus::BAD_RANGE;
                }
                // The range is walked with a 64-bit counter so a range ending at the largest U32 still ends
                for (U64 number = first; number <= last; number++) {
                    const EmgControlLineStatus status = addTest(out, static_cast<U32>(number));
                    if (status != EmgControlLineStatus::OK) {
                        return status;
                    }
                }
            } else {
                const EmgControlLineStatus status = addTest(out, first);
                if (status != EmgControlLineStatus::OK) {
                    return status;
                }
            }
            if (cursor.peek() == ',') {
                cursor.advance();
                continue;
            }
            break;
        }
    }

    // Nothing but white space may follow the list. Accepting extra words would hide a space typed inside a list
    // such as "1, 3", which would then silently run only test 1.
    cursor.skipSpace();
    if (!cursor.atEnd()) {
        return EmgControlLineStatus::BAD_SYNTAX;
    }
    return EmgControlLineStatus::OK;
}

}  // namespace Svc
