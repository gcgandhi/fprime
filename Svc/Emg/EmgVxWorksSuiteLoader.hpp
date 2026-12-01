// ======================================================================
// \title  EmgVxWorksSuiteLoader.hpp
// \brief  Loads suites as VxWorks object modules
// ======================================================================

#ifndef Svc_EmgVxWorksSuiteLoader_HPP
#define Svc_EmgVxWorksSuiteLoader_HPP

#include <Svc/Emg/EmgSuiteLoader.hpp>
#include <Svc/Emg/EmgVxWorksApi.hpp>
#include <config/FppConstantsAc.hpp>

namespace Svc {

//! Loads <directory>/<suite>.o with the VxWorks module loader
//!
//! A VxWorks module is a relocatable object, so a suite here is a plain `.o` and not a shared object. Its symbols are
//! put in the system symbol table, which is global: a suite's functions must have names no other loaded code uses,
//! and `<suite>_emg_register` is such a name by convention.
//!
//! VxWorks unloads a module by the name of its object file and the directory, so the loader keeps both for each
//! suite it has loaded, in a small fixed set of slots. The handle it returns is a pointer to a slot.
class EmgVxWorksSuiteLoader final : public EmgSuiteLoader {
  public:
    //! Suites that can be loaded at once. EmgRunner loads one at a time; the rest is room for other users.
    enum : FwSizeType { MAX_LOADED = 4 };

    //! \param api  the VxWorks calls; must outlive the loader
    explicit EmgVxWorksSuiteLoader(EmgVxWorksApi& api);

    //! Unloads whatever is still loaded
    ~EmgVxWorksSuiteLoader() override;

    EmgLoadStatus load(const char* directory, const char* suiteName, EmgLoadedSuite& loaded) override;
    void* lookup(const EmgLoadedSuite& loaded, const char* functionName) override;
    void unload(EmgLoadedSuite& loaded) override;

    //! File extension this loader looks for, with its dot
    static const char* extension();

    //! Times VxWorks refused to unload a module; the slot is freed anyway, so the module stays loaded
    U32 unloadFailures() const;

    //! Number of suites currently loaded
    FwSizeType numLoaded() const;

  private:
    struct Slot {
        bool used;                                                   //!< holds a loaded suite
        char objectName[Svc::EmgCfg::MAX_SUITE_NAME_LEN + 8];        //!< "<suite>.o", the name VxWorks unloads by
        char directory[Svc::EmgCfg::MAX_PATH_LEN];                   //!< where it was loaded from
    };

    //! The slot a handle points to; asserts that it is one of this loader's
    Slot& slotFor(const EmgLoadedSuite& loaded) const;

    EmgVxWorksApi& m_api;
    U32 m_unloadFailures;
    mutable Slot m_slots[MAX_LOADED];
};

}  // namespace Svc

#endif
