// ======================================================================
// \title  EmgVxWorksApiImpl.cpp
// \brief  The calls to VxWorks behind EmgVxWorksApi
//
// This file is compiled only for a VxWorks target. It has not been compiled or run: there is no VxWorks toolchain
// where it was written. The calls follow the module loading the earlier flight test harness did on VxWorks:
// open the object file, loadModule it with all symbols, close it, look a function up in the system symbol table,
// and unload the module by file name and path. Check it against the headers of the VxWorks version in use.
// ======================================================================

#include <Svc/Emg/EmgVxWorksApi.hpp>

#include <fcntl.h>
#include <ioLib.h>
#include <loadLib.h>
#include <symLib.h>
#include <sysSymTbl.h>
#include <unldLib.h>

namespace Svc {

namespace {

class VxWorksSystemApi final : public EmgVxWorksApi {
  public:
    I32 openRead(const char* path) override {
        // O_RDONLY, mode 0 as the mode only matters when creating
        return static_cast<I32>(::open(path, O_RDONLY, 0));
    }

    void closeFile(I32 descriptor) override {
        // A close that fails has nothing to recover: the descriptor is no longer used either way
        (void)::close(descriptor);
    }

    bool loadModule(I32 descriptor) override {
        // LOAD_ALL_SYMBOLS makes local and global symbols visible, so a suite's register and cleanup functions are
        // found even if the suite declares them without external linkage.
        return ::loadModule(descriptor, LOAD_ALL_SYMBOLS) != nullptr;
    }

    bool findFunction(const char* name, void*& address) override {
        // symFindByNameAndType takes a non-const name and returns the address through a char*. The name is not
        // modified, and the address is passed on as void*.
        char* symbol = nullptr;
        SYM_TYPE type = 0;
        const STATUS status = ::symFindByNameAndType(sysSymTbl, const_cast<char*>(name), &symbol, &type, SYM_TEXT,
                                                     SYM_TEXT);
        if (status != OK) {
            return false;
        }
        address = symbol;
        return true;
    }

    bool unloadByNameAndPath(const char* objectName, const char* directory) override {
        // As the earlier harness did: the name of the object file, the directory it came from, and no options
        return ::unldByNameAndPath(const_cast<char*>(objectName), const_cast<char*>(directory), 0) != ERROR;
    }
};

}  // namespace

EmgVxWorksApi& emgVxWorksSystemApi() {
    static VxWorksSystemApi api;
    return api;
}

}  // namespace Svc
