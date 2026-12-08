####
# F Prime CMakeLists.txt:
#
# SOURCES: list of source files (to be compiled)
# AUTOCODER_INPUTS: list of files to be passed to the autocoders
# DEPENDS: list of libraries that this module depends on
####

# The calls to VxWorks are compiled only for a VxWorks target, as FatalHandler picks its platform source. The loader
# that uses them is built everywhere, and is tested against a fake of the calls, so its decisions are checked on any
# host.
set(EMG_PLATFORM_SOURCES "")
if (CMAKE_SYSTEM_NAME STREQUAL "VxWorks")
    list(APPEND EMG_PLATFORM_SOURCES "${CMAKE_CURRENT_LIST_DIR}/EmgVxWorksApiImpl.cpp")
endif()

register_fprime_module(
  AUTOCODER_INPUTS
    "${CMAKE_CURRENT_LIST_DIR}/Emg.fpp"
  SOURCES
    "${CMAKE_CURRENT_LIST_DIR}/Emg.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgCmdTracker.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgControlFile.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgControlLine.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgDataProduct.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgEventHistory.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgFatalLog.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgLog.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgPersistentState.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgPosixSuiteLoader.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgRunner.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgTlmHistory.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgVxWorksSuiteLoader.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgWait.cpp"
    ${EMG_PLATFORM_SOURCES}
  HEADERS
    "${CMAKE_CURRENT_LIST_DIR}/Emg.hpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgCmdTracker.hpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgControlFile.hpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgControlLine.hpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgDataProduct.hpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgEventHistory.hpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgFatalLog.hpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgLog.hpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgPersistentState.hpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgPosixSuiteLoader.hpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgRunner.hpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgSuite.hpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgSuiteLoader.hpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgTlmHistory.hpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgTlmMatch.hpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgVxWorksApi.hpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgVxWorksSuiteLoader.hpp"
    "${CMAKE_CURRENT_LIST_DIR}/EmgWait.hpp"
  DEPENDS
    Fw_Types
    Fw_Log
    Fw_Cmd
    Fw_Dp
    Fw_Buffer
    Fw_Com
    Fw_Tlm
    Os
    Utils_Hash
)

register_fprime_ut(
  AUTOCODER_INPUTS
    "${CMAKE_CURRENT_LIST_DIR}/Emg.fpp"
  SOURCES
    "${CMAKE_CURRENT_LIST_DIR}/test/ut/EmgModel.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/test/ut/EmgTester.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/test/ut/EmgTestMain.cpp"
  DEPENDS
    STest
  UT_AUTO_HELPERS
)

# Suites loaded by the unit tests, built as shared objects the way a real suite is. They are only meaningful in a
# unit-test build, and each one exports <name>_emg_register under its own name.
if (BUILD_TESTING)
    set(EMG_FIXTURE_DIR "${CMAKE_CURRENT_BINARY_DIR}/fixture_suites")
    # A suite is a shared object named <suite>.so on Linux and <suite>.dylib on macOS, which is what the POSIX loader
    # looks for. CMake's own module suffix is .so on both, so the extension is chosen here instead.
    if (APPLE)
        set(EMG_FIXTURE_EXTENSION ".dylib")
    else()
        set(EMG_FIXTURE_EXTENSION ".so")
    endif()
    foreach(FIXTURE fixtureA fixtureB fixtureNoCleanup)
        add_library(${FIXTURE} MODULE "${CMAKE_CURRENT_LIST_DIR}/test/ut/suites/EmgFixtureSuite.cpp")
        # MODULE libraries get no "lib" prefix with this, so the file is exactly <name>.so / <name>.dylib
        set_target_properties(${FIXTURE} PROPERTIES
            PREFIX ""
            SUFFIX "${EMG_FIXTURE_EXTENSION}"
            LIBRARY_OUTPUT_DIRECTORY "${EMG_FIXTURE_DIR}")
        target_compile_definitions(${FIXTURE} PRIVATE FIXTURE_SUITE=${FIXTURE})
        # Resolved against the unit-test executable at load time; the suite links nothing of its own
        if (APPLE)
            target_link_options(${FIXTURE} PRIVATE -undefined dynamic_lookup)
        endif()
        target_include_directories(${FIXTURE} PRIVATE "${FPRIME_FRAMEWORK_PATH}")
    endforeach()
    target_compile_definitions(fixtureA PRIVATE FIXTURE_HAS_CLEANUP)
    target_compile_definitions(fixtureB PRIVATE FIXTURE_HAS_CLEANUP)
    # The unit-test executable exports its symbols so a loaded suite can call Svc::Emg, and the fixtures are built
    # before the tests run
    if (TARGET "${FPRIME_CURRENT_MODULE}_ut_exe")
        add_dependencies("${FPRIME_CURRENT_MODULE}_ut_exe" fixtureA fixtureB fixtureNoCleanup)
        target_compile_definitions("${FPRIME_CURRENT_MODULE}_ut_exe" PRIVATE
            EMG_FIXTURE_DIR="${EMG_FIXTURE_DIR}"
            EMG_FIXTURE_EXTENSION="${EMG_FIXTURE_EXTENSION}")
        # Without this the executable's symbols are not visible to a loaded suite, and dlopen with RTLD_NOW refuses a
        # suite that calls Svc::Emg. Linux needs -rdynamic; macOS exports the symbols of an executable by default only
        # when asked to.
        if (APPLE)
            target_link_options("${FPRIME_CURRENT_MODULE}_ut_exe" PRIVATE -Wl,-export_dynamic)
        else()
            target_link_options("${FPRIME_CURRENT_MODULE}_ut_exe" PRIVATE -rdynamic)
        endif()
    endif()
endif()
