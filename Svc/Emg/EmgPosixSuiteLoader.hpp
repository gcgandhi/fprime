// ======================================================================
// \title  EmgPosixSuiteLoader.hpp
// \brief  Loads suites with dlopen; serves Linux and, for development, macOS
// ======================================================================

#ifndef Svc_EmgPosixSuiteLoader_HPP
#define Svc_EmgPosixSuiteLoader_HPP

#include <Svc/Emg/EmgSuiteLoader.hpp>

namespace Svc {

//! Loads <directory>/<suite>.so (<suite>.dylib on macOS) with dlopen
class EmgPosixSuiteLoader final : public EmgSuiteLoader {
  public:
    EmgPosixSuiteLoader() = default;
    ~EmgPosixSuiteLoader() override = default;

    EmgLoadStatus load(const char* directory, const char* suiteName, EmgLoadedSuite& loaded) override;
    void* lookup(const EmgLoadedSuite& loaded, const char* functionName) override;
    void unload(EmgLoadedSuite& loaded) override;

    //! File extension this build looks for, with its dot
    static const char* extension();
};

}  // namespace Svc

#endif
