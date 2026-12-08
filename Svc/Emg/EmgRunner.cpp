// ======================================================================
// \title  EmgRunner.cpp
// \brief  Decides which test runs next, and loads and unloads suites
// ======================================================================

#include <Fw/Types/Assert.hpp>
#include <Svc/Emg/EmgRunner.hpp>
#include <cstdio>
#include <cstring>

namespace Svc {

namespace {

constexpr FwSizeType MAX_TESTS = static_cast<FwSizeType>(Svc::EmgCfg::MAX_TESTS_PER_SUITE);
constexpr U32 MAX_LINES = static_cast<U32>(Svc::EmgCfg::MAX_CONTROL_LINES);
// "<suite>_emg_register" and "<suite>_emg_cleanup" are the longest names looked up. A suite name is at most
// MAX_SUITE_NAME_LEN - 1 characters, so with a suffix and the terminator the symbol always fits in this size.
constexpr FwSizeType SYMBOL_SIZE = static_cast<FwSizeType>(Svc::EmgCfg::MAX_SUITE_NAME_LEN) + 16;
static_assert(SYMBOL_SIZE >= (static_cast<FwSizeType>(Svc::EmgCfg::MAX_SUITE_NAME_LEN) - 1) + sizeof("_emg_register"),
              "the symbol buffer must hold the longest suite name plus the longest suffix and a terminator");
static_assert(sizeof("_emg_register") >= sizeof("_emg_cleanup"), "register is the longer suffix");

//! Write "<suite><suffix>" into buffer; false if it does not fit
bool makeSymbol(char* buffer, FwSizeType size, const char* suite, const char* suffix) {
    const int written = ::snprintf(buffer, static_cast<size_t>(size), "%s%s", suite, suffix);
    return (written >= 0) && (static_cast<FwSizeType>(written) < size);
}

//! Copy a zero-terminated name, truncating; the destination is always terminated
void copyName(char* destination, FwSizeType size, const char* source) {
    FW_ASSERT(size > 0);
    const FwSizeType length = ::strnlen(source, size - 1);
    (void)::memcpy(destination, source, static_cast<size_t>(length));
    destination[length] = '\0';
}

}  // namespace

EmgNext::EmgNext()
    : kind(EmgNextKind::DONE),
      test(nullptr),
      suiteLine(0),
      testNumber(0),
      controlStatus(EmgControlFileStatus::OK),
      fileLine(0),
      problem(EmgSuiteProblem::NONE),
      suite() {}

EmgRunner::EmgRunner()
    : m_controlFile(nullptr),
      m_loader(nullptr),
      m_directory(),
      m_loaded(),
      m_loadedName(),
      m_unloadAfterTest(false),
      m_order(),
      m_orderCount(0),
      m_table(nullptr),
      m_cleanup(nullptr),
      m_cleanups(0) {}

EmgRunner::~EmgRunner() {
    this->unloadSuite();
}

bool EmgRunner::configure(const EmgControlFile& controlFile, EmgSuiteLoader& loader, const char* directory) {
    FW_ASSERT(directory != nullptr);
    // A runner with a suite loaded would lose track of how to unload it
    this->unloadSuite();
    this->m_controlFile = nullptr;
    this->m_loader = nullptr;
    this->m_directory[0] = '\0';
    const FwSizeType length = ::strnlen(directory, sizeof(this->m_directory));
    // A directory that does not fit would be cut short and name another place, so it is refused
    if (length >= sizeof(this->m_directory)) {
        return false;
    }
    (void)::memcpy(this->m_directory, directory, static_cast<size_t>(length));
    this->m_directory[length] = '\0';
    this->m_controlFile = &controlFile;
    this->m_loader = &loader;
    return true;
}

bool EmgRunner::isConfigured() const {
    return (this->m_controlFile != nullptr) && (this->m_loader != nullptr);
}

bool EmgRunner::isLoaded() const {
    return this->m_loaded.isLoaded();
}

U32 EmgRunner::loadedNumTests() const {
    return (this->m_table != nullptr) ? this->m_table->numTests : 0U;
}

bool EmgRunner::isLastTestOfSuite() const {
    return this->m_unloadAfterTest;
}

U32 EmgRunner::cleanupsCalled() const {
    return this->m_cleanups;
}

void EmgRunner::unloadSuite() {
    if (!this->m_loaded.isLoaded()) {
        this->m_unloadAfterTest = false;
        return;
    }
    // The cleanup function lives in the object, so it must run before the object goes
    if (this->m_cleanup != nullptr) {
        this->m_cleanup();
        this->m_cleanups++;
    }
    FW_ASSERT(this->m_loader != nullptr);
    this->m_loader->unload(this->m_loaded);
    this->m_table = nullptr;
    this->m_cleanup = nullptr;
    this->m_loadedName[0] = '\0';
    this->m_orderCount = 0;
    this->m_unloadAfterTest = false;
}

void EmgRunner::finishTest() {
    if (this->m_unloadAfterTest) {
        this->unloadSuite();
    }
}

bool EmgRunner::loadSuite(const EmgControlLine& line, EmgSuiteProblem& problem) {
    problem = EmgSuiteProblem::NONE;
    FW_ASSERT(this->m_loader != nullptr);
    const EmgLoadStatus status = this->m_loader->load(this->m_directory, line.suite, this->m_loaded);
    switch (status) {
        case EmgLoadStatus::OK:
            break;
        case EmgLoadStatus::FILE_NOT_FOUND:
            problem = EmgSuiteProblem::FILE_NOT_FOUND;
            return false;
        case EmgLoadStatus::NOT_SUPPORTED:
            problem = EmgSuiteProblem::NOT_SUPPORTED;
            return false;
        case EmgLoadStatus::LOAD_FAILED:
        case EmgLoadStatus::NAME_TOO_LONG:
        default:
            problem = EmgSuiteProblem::LOAD_FAILED;
            return false;
    }

    char symbol[SYMBOL_SIZE];
    // The name fits, by the static_asserts above, so a failure here is a programming error
    const bool registerNameFits = makeSymbol(symbol, sizeof(symbol), line.suite, "_emg_register");
    FW_ASSERT(registerNameFits);
    void* const registerAddress = this->m_loader->lookup(this->m_loaded, symbol);
    if (registerAddress == nullptr) {
        this->m_loader->unload(this->m_loaded);
        problem = EmgSuiteProblem::NO_REGISTER_FN;
        return false;
    }
    // reinterpret_cast: a loader returns a function's address as void*. POSIX requires that a void* returned by
    // dlsym for a function can be converted back to a function pointer, and C++11 and later make that conversion
    // conditionally supported with that meaning.
    const EmgRegisterFunction registerFunction = reinterpret_cast<EmgRegisterFunction>(registerAddress);
    const EmgSuiteTable* const table = registerFunction();

    // The table is data from another object, so it is checked before it is trusted: a wrong version or a table
    // that is cut short would be read through the wrong layout
    bool valid = (table != nullptr) && (table->abiVersion == EMG_SUITE_ABI_VERSION) && (table->tests != nullptr) &&
                 (table->numTests >= 1U) && (table->numTests <= static_cast<U32>(MAX_TESTS));
    for (U32 i = 0; valid && (i < table->numTests); i++) {
        const EmgTestCase& test = table->tests[i];
        valid = (test.number >= 1U) && (test.function != nullptr) && (test.requirement != nullptr) &&
                (test.description != nullptr);
        // A number used twice would make "test 3" mean two tests
        for (U32 j = 0; valid && (j < i); j++) {
            valid = (table->tests[j].number != test.number);
        }
    }
    if (!valid) {
        this->m_loader->unload(this->m_loaded);
        problem = EmgSuiteProblem::REGISTER_FAILED;
        return false;
    }

    this->m_table = table;
    copyName(this->m_loadedName, sizeof(this->m_loadedName), line.suite);
    this->m_cleanup = nullptr;
    const bool cleanupNameFits = makeSymbol(symbol, sizeof(symbol), line.suite, "_emg_cleanup");
    FW_ASSERT(cleanupNameFits);
    void* const cleanupAddress = this->m_loader->lookup(this->m_loaded, symbol);
    if (cleanupAddress != nullptr) {
        // reinterpret_cast: same conversion and reason as for the register function above
        this->m_cleanup = reinterpret_cast<EmgCleanupFunction>(cleanupAddress);
    }
    return true;
}

FwSizeType EmgRunner::selectTests(const EmgControlLine& line, U32* order, FwSizeType capacity) const {
    FW_ASSERT(this->m_table != nullptr);
    FwSizeType count = 0;
    if (line.all) {
        for (U32 i = 0; (i < this->m_table->numTests) && (count < capacity); i++) {
            order[count] = this->m_table->tests[i].number;
            count++;
        }
    } else {
        for (FwSizeType i = 0; (i < line.numTests) && (count < capacity); i++) {
            order[count] = line.tests[i];
            count++;
        }
    }
    return count;
}

const EmgTestCase* EmgRunner::findTest(U32 number) const {
    // Only called with a suite loaded: next() loads one before it looks for a test
    FW_ASSERT(this->m_table != nullptr);
    for (U32 i = 0; i < this->m_table->numTests; i++) {
        if (this->m_table->tests[i].number == number) {
            return &this->m_table->tests[i];
        }
    }
    return nullptr;
}

EmgNext EmgRunner::next(const EmgPersistentState& state) {
    EmgNext result;
    FW_ASSERT(this->isConfigured());
    const U32 suiteLine = state.nextSuiteLine;
    if (suiteLine == 0U) {
        this->unloadSuite();
        result.kind = EmgNextKind::DONE;
        return result;
    }

    EmgControlLine line;
    U32 fileLine = 0;
    const EmgControlFileStatus status = this->m_controlFile->read(suiteLine, line, fileLine);
    if (status == EmgControlFileStatus::NO_MORE_LINES) {
        this->unloadSuite();
        result.kind = EmgNextKind::DONE;
        return result;
    }
    if (status != EmgControlFileStatus::OK) {
        this->unloadSuite();
        result.kind = EmgNextKind::CONTROL_ERROR;
        result.controlStatus = status;
        result.fileLine = fileLine;
        result.suiteLine = suiteLine;
        return result;
    }
    result.suiteLine = suiteLine;
    copyName(result.suite, sizeof(result.suite), line.suite);

    // A suite already loaded for this line is kept, so its tests share whatever state the suite keeps
    const bool alreadyLoaded = this->m_loaded.isLoaded() && (::strcmp(this->m_loadedName, line.suite) == 0);
    if (!alreadyLoaded) {
        this->unloadSuite();
        EmgSuiteProblem problem = EmgSuiteProblem::NONE;
        if (!this->loadSuite(line, problem)) {
            result.kind = EmgNextKind::LOAD_ERROR;
            result.problem = problem;
            return result;
        }
    }

    this->m_orderCount = this->selectTests(line, this->m_order, MAX_TESTS);
    // A line always names at least one test: a list holds one or more numbers, and a suite holds at least one
    FW_ASSERT(this->m_orderCount >= 1, static_cast<FwAssertArgType>(this->m_orderCount));
    FW_ASSERT(this->m_orderCount <= MAX_TESTS, static_cast<FwAssertArgType>(this->m_orderCount));

    U32 wanted = state.nextTestNum;
    if (wanted == EmgPersistentState::NO_TEST) {
        wanted = this->m_order[0];
    }
    result.testNumber = wanted;

    bool inLine = false;
    for (FwSizeType i = 0; i < this->m_orderCount; i++) {
        inLine = inLine || (this->m_order[i] == wanted);
    }
    const EmgTestCase* const test = this->findTest(wanted);
    if (!inLine || (test == nullptr)) {
        result.kind = EmgNextKind::MISSING_TEST;
        return result;
    }
    result.kind = EmgNextKind::TEST;
    result.test = test;
    return result;
}

EmgControlFileStatus EmgRunner::advance(EmgPersistentState& state, const EmgNext& chosen, U32& fileLine) {
    fileLine = 0;
    FW_ASSERT(this->isConfigured());
    FW_ASSERT((chosen.kind == EmgNextKind::TEST) || (chosen.kind == EmgNextKind::MISSING_TEST),
              static_cast<FwAssertArgType>(chosen.kind));
    FW_ASSERT(chosen.suiteLine == state.nextSuiteLine, static_cast<FwAssertArgType>(chosen.suiteLine),
              static_cast<FwAssertArgType>(state.nextSuiteLine));
    // The order was built by next() for this line; it bounds the index below
    FW_ASSERT(this->m_orderCount <= MAX_TESTS, static_cast<FwAssertArgType>(this->m_orderCount));

    FwSizeType index = this->m_orderCount;  // past the end means "not in the line"
    for (FwSizeType i = 0; i < this->m_orderCount; i++) {
        if (this->m_order[i] == chosen.testNumber) {
            index = i;
            break;
        }
    }
    if ((index < this->m_orderCount) && ((index + 1) < this->m_orderCount)) {
        state.nextTestNum = this->m_order[index + 1];
        this->m_unloadAfterTest = false;
        return EmgControlFileStatus::OK;
    }

    // The last test of this line, or a test the line does not name: move to the following line
    this->m_unloadAfterTest = true;
    state.nextTestNum = EmgPersistentState::NO_TEST;
    if (chosen.suiteLine >= MAX_LINES) {
        state.nextSuiteLine = 0U;
        return EmgControlFileStatus::NO_MORE_LINES;
    }
    const U32 following = chosen.suiteLine + 1U;
    EmgControlLine ignored;
    const EmgControlFileStatus status = this->m_controlFile->read(following, ignored, fileLine);
    if (status == EmgControlFileStatus::OK) {
        state.nextSuiteLine = following;
        return EmgControlFileStatus::OK;
    }
    // No following line ends the run, and so does one that cannot be read: nothing after it can be trusted
    state.nextSuiteLine = 0U;
    if (status == EmgControlFileStatus::NO_MORE_LINES) {
        fileLine = 0;
    }
    return status;
}

}  // namespace Svc
