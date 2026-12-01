// ======================================================================
// \title  EmgPosixSuiteLoader.cpp
// \brief  Loads suites with dlopen; serves Linux and, for development, macOS
// ======================================================================

#include <Fw/Types/Assert.hpp>
#include <Os/FileSystem.hpp>
#include <Svc/Emg/EmgPosixSuiteLoader.hpp>
#include <config/FppConstantsAc.hpp>
#include <dlfcn.h>
#include <cstdio>
#include <cstring>

namespace Svc {

namespace {
constexpr FwSizeType PATH_SIZE = static_cast<FwSizeType>(Svc::EmgCfg::MAX_PATH_LEN);
}

const char* EmgPosixSuiteLoader::extension() {
#if defined(TGT_OS_TYPE_DARWIN)
    return ".dylib";
#else
    return ".so";
#endif
}

EmgLoadStatus EmgPosixSuiteLoader::load(const char* directory, const char* suiteName, EmgLoadedSuite& loaded) {
    FW_ASSERT(directory != nullptr);
    FW_ASSERT(suiteName != nullptr);
    loaded.handle = nullptr;

    char path[PATH_SIZE];
    const int written = ::snprintf(path, sizeof(path), "%s/%s%s", directory, suiteName, extension());
    // snprintf reports the length it wanted; a negative value is an error and a value at or past the size is cut off
    if ((written < 0) || (static_cast<FwSizeType>(written) >= sizeof(path))) {
        return EmgLoadStatus::NAME_TOO_LONG;
    }
    // Checked first so a missing file is told apart from one that exists but will not load
    if (Os::FileSystem::getPathType(path) != Os::FileSystem::PathType::FILE) {
        return EmgLoadStatus::FILE_NOT_FOUND;
    }
    // RTLD_NOW so an unresolved symbol fails here, not in the middle of a test; RTLD_LOCAL so one suite's
    // symbols never satisfy another's
    void* const handle = ::dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) {
        return EmgLoadStatus::LOAD_FAILED;
    }
    loaded.handle = handle;
    return EmgLoadStatus::OK;
}

void* EmgPosixSuiteLoader::lookup(const EmgLoadedSuite& loaded, const char* functionName) {
    FW_ASSERT(functionName != nullptr);
    if (!loaded.isLoaded()) {
        return nullptr;
    }
    return ::dlsym(loaded.handle, functionName);
}

void EmgPosixSuiteLoader::unload(EmgLoadedSuite& loaded) {
    if (loaded.isLoaded()) {
        // A close that fails leaves the object mapped, which wastes memory but harms nothing; there is no recovery
        (void)::dlclose(loaded.handle);
        loaded.handle = nullptr;
    }
}

}  // namespace Svc
