// ======================================================================
// \title  EmgSuiteLoader.hpp
// \brief  The only way Svc::Emg reaches the operating system's object loading
//
// A platform supports Svc::Emg by providing an implementation of this interface. It exposes no type that is
// specific to one loader: a loaded suite is an opaque handle.
// ======================================================================

#ifndef Svc_EmgSuiteLoader_HPP
#define Svc_EmgSuiteLoader_HPP

#include <Fw/FPrimeBasicTypes.hpp>

namespace Svc {

//! Why a suite could not be loaded
enum class EmgLoadStatus : U8 {
    OK,               //!< loaded
    FILE_NOT_FOUND,   //!< no object file for the suite in the directory
    LOAD_FAILED,      //!< the loader rejected the file
    NAME_TOO_LONG,    //!< the directory and suite name do not fit in a path
    NOT_SUPPORTED     //!< this platform has no loader
};

//! Opaque handle to a loaded suite; its meaning belongs to the loader that returned it
struct EmgLoadedSuite {
    void* handle;  //!< loader-defined; null means nothing is loaded

    EmgLoadedSuite() : handle(nullptr) {}
    bool isLoaded() const { return this->handle != nullptr; }
};

class EmgSuiteLoader {
  public:
    virtual ~EmgSuiteLoader() = default;

    //! Load the object for a suite
    //!
    //! The loader chooses the file name from the directory and the suite name, because the extension differs
    //! by platform. On any status but OK, loaded is left unloaded.
    virtual EmgLoadStatus load(const char* directory, const char* suiteName, EmgLoadedSuite& loaded) = 0;

    //! Find a function in a loaded suite by its unmangled name
    //! \return the function's address, or null if the suite has no such function
    virtual void* lookup(const EmgLoadedSuite& loaded, const char* functionName) = 0;

    //! Unload a suite. A suite that is not loaded is ignored; afterwards loaded is unloaded.
    virtual void unload(EmgLoadedSuite& loaded) = 0;

  protected:
    EmgSuiteLoader() = default;
    EmgSuiteLoader(const EmgSuiteLoader&) = delete;
    EmgSuiteLoader& operator=(const EmgSuiteLoader&) = delete;
};

}  // namespace Svc

#endif
