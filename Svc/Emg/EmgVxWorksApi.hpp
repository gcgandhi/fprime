// ======================================================================
// \title  EmgVxWorksApi.hpp
// \brief  The VxWorks module-loading calls that EmgVxWorksSuiteLoader makes, behind an interface
//
// The loader's decisions (which file, in what order, what to close, which error) do not depend on VxWorks, so they
// live in EmgVxWorksSuiteLoader and are tested on any host against a fake of this interface. Only the
// implementation in EmgVxWorksApiImpl.cpp calls VxWorks, and it is built only for a VxWorks target.
// ======================================================================

#ifndef Svc_EmgVxWorksApi_HPP
#define Svc_EmgVxWorksApi_HPP

#include <Fw/FPrimeBasicTypes.hpp>

namespace Svc {

class EmgVxWorksApi {
  public:
    virtual ~EmgVxWorksApi() = default;

    //! Open a file for reading
    //! \return a file descriptor, or a negative value if it could not be opened
    virtual I32 openRead(const char* path) = 0;

    //! Close a file opened by openRead
    virtual void closeFile(I32 descriptor) = 0;

    //! Load the object file open on descriptor, making all its symbols visible in the system symbol table
    //! \return true if it loaded
    virtual bool loadModule(I32 descriptor) = 0;

    //! Find a function in the system symbol table
    //! \return true if there is a text symbol by that name, whose address is then stored in address
    virtual bool findFunction(const char* name, void*& address) = 0;

    //! Unload a module by the name of its object file and the directory it was loaded from
    //! \return true if it unloaded
    virtual bool unloadByNameAndPath(const char* objectName, const char* directory) = 0;

  protected:
    EmgVxWorksApi() = default;
    EmgVxWorksApi(const EmgVxWorksApi&) = delete;
    EmgVxWorksApi& operator=(const EmgVxWorksApi&) = delete;
};

//! The implementation that calls VxWorks; defined only in a VxWorks build
//! \return a reference to a single shared instance
EmgVxWorksApi& emgVxWorksSystemApi();

}  // namespace Svc

#endif
