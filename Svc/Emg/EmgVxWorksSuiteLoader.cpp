// ======================================================================
// \title  EmgVxWorksSuiteLoader.cpp
// \brief  Loads suites as VxWorks object modules
// ======================================================================

#include <Fw/Types/Assert.hpp>
#include <Os/FileSystem.hpp>
#include <Svc/Emg/EmgVxWorksSuiteLoader.hpp>
#include <cstdio>
#include <cstring>

namespace Svc {

namespace {
constexpr FwSizeType PATH_SIZE = static_cast<FwSizeType>(Svc::EmgCfg::MAX_PATH_LEN);
}  // namespace

const char* EmgVxWorksSuiteLoader::extension() {
    return ".o";
}

EmgVxWorksSuiteLoader::EmgVxWorksSuiteLoader(EmgVxWorksApi& api) : m_api(api), m_unloadFailures(0), m_slots() {}

EmgVxWorksSuiteLoader::~EmgVxWorksSuiteLoader() {
    for (FwSizeType i = 0; i < MAX_LOADED; i++) {
        if (this->m_slots[i].used) {
            EmgLoadedSuite loaded;
            loaded.handle = &this->m_slots[i];
            this->unload(loaded);
        }
    }
}

U32 EmgVxWorksSuiteLoader::unloadFailures() const {
    return this->m_unloadFailures;
}

FwSizeType EmgVxWorksSuiteLoader::numLoaded() const {
    FwSizeType count = 0;
    for (FwSizeType i = 0; i < MAX_LOADED; i++) {
        if (this->m_slots[i].used) {
            count++;
        }
    }
    return count;
}

EmgVxWorksSuiteLoader::Slot& EmgVxWorksSuiteLoader::slotFor(const EmgLoadedSuite& loaded) const {
    FW_ASSERT(loaded.handle != nullptr);
    // A handle is the address of one of this loader's slots; anything else is memory that was never returned by
    // load(), and acting on it would unload a module this loader does not own. The search is bounded by the slot
    // count, and ends at the matching slot.
    FwSizeType found = MAX_LOADED;
    for (FwSizeType i = 0; i < MAX_LOADED; i++) {
        if (loaded.handle == &this->m_slots[i]) {
            found = i;
        }
    }
    FW_ASSERT(found < MAX_LOADED, static_cast<FwAssertArgType>(found));
    FW_ASSERT(this->m_slots[found].used, static_cast<FwAssertArgType>(found));
    return this->m_slots[found];
}

EmgLoadStatus EmgVxWorksSuiteLoader::load(const char* directory, const char* suiteName, EmgLoadedSuite& loaded) {
    FW_ASSERT(directory != nullptr);
    FW_ASSERT(suiteName != nullptr);
    loaded.handle = nullptr;

    // Names are checked before anything is opened, so a name that does not fit never reaches VxWorks cut short
    Slot candidate{};
    const int objectWritten =
        ::snprintf(candidate.objectName, sizeof(candidate.objectName), "%s%s", suiteName, extension());
    const int directoryWritten = ::snprintf(candidate.directory, sizeof(candidate.directory), "%s", directory);
    char path[PATH_SIZE];
    const int pathWritten = ::snprintf(path, sizeof(path), "%s/%s%s", directory, suiteName, extension());
    if ((objectWritten < 0) || (static_cast<FwSizeType>(objectWritten) >= sizeof(candidate.objectName)) ||
        (directoryWritten < 0) || (static_cast<FwSizeType>(directoryWritten) >= sizeof(candidate.directory)) ||
        (pathWritten < 0) || (static_cast<FwSizeType>(pathWritten) >= sizeof(path))) {
        return EmgLoadStatus::NAME_TOO_LONG;
    }

    FwSizeType free = MAX_LOADED;
    for (FwSizeType i = 0; i < MAX_LOADED; i++) {
        if (!this->m_slots[i].used) {
            free = i;
            break;
        }
    }
    if (free == MAX_LOADED) {
        return EmgLoadStatus::LOAD_FAILED;  // every slot is in use
    }

    // Checked first so a missing file is told apart from one that exists but will not load
    if (Os::FileSystem::getPathType(path) != Os::FileSystem::PathType::FILE) {
        return EmgLoadStatus::FILE_NOT_FOUND;
    }

    const I32 descriptor = this->m_api.openRead(path);
    if (descriptor < 0) {
        return EmgLoadStatus::LOAD_FAILED;
    }
    const bool loadedOk = this->m_api.loadModule(descriptor);
    // The file is closed whether or not it loaded: the loader reads it during loadModule and keeps no descriptor
    this->m_api.closeFile(descriptor);
    if (!loadedOk) {
        return EmgLoadStatus::LOAD_FAILED;
    }

    candidate.used = true;
    this->m_slots[free] = candidate;
    loaded.handle = &this->m_slots[free];
    return EmgLoadStatus::OK;
}

void* EmgVxWorksSuiteLoader::lookup(const EmgLoadedSuite& loaded, const char* functionName) {
    FW_ASSERT(functionName != nullptr);
    if (!loaded.isLoaded()) {
        return nullptr;
    }
    // Checked so a handle that is not one of this loader's is caught, though the search below is by name only: the
    // system symbol table is global and does not say which module a symbol came from
    static_cast<void>(this->slotFor(loaded));
    void* address = nullptr;
    if (!this->m_api.findFunction(functionName, address)) {
        return nullptr;
    }
    return address;
}

void EmgVxWorksSuiteLoader::unload(EmgLoadedSuite& loaded) {
    if (!loaded.isLoaded()) {
        return;
    }
    Slot& slot = this->slotFor(loaded);
    if (!this->m_api.unloadByNameAndPath(slot.objectName, slot.directory)) {
        // There is no recovery: the module stays in memory. The slot is freed anyway so the suite can be loaded
        // again; the count is kept so a deployment can see it happen.
        this->m_unloadFailures++;
    }
    slot.used = false;
    slot.objectName[0] = '\0';
    slot.directory[0] = '\0';
    loaded.handle = nullptr;
}

}  // namespace Svc
