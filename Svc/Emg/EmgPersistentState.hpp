// ======================================================================
// \title  EmgPersistentState.hpp
// \brief  State that Svc::Emg keeps across a warm reset
// ======================================================================

#ifndef Svc_EmgPersistentState_HPP
#define Svc_EmgPersistentState_HPP

#include <Fw/FPrimeBasicTypes.hpp>
#include <config/FppConstantsAc.hpp>

namespace Svc {

//! Categories of check counted separately; matches Svc::Emg::CheckCategory
enum : FwSizeType { EMG_CHECK_CATEGORY_COUNT = 8 };

//! The layout of the memory that survives a reset
//!
//! The memory is obtained from an Fw::MemAllocator. It is trusted only if the
//! allocator reports it recoverable and the magic, version and CRC are valid;
//! otherwise it is initialized. Every field is fixed-width so the layout does
//! not depend on the compiler.
struct EmgPersistentState {
    //! Constants are enumerators so no out-of-class definition is needed in C++14
    enum : U32 {
        MAGIC = 0x454D4750U,    //!< Identifies memory that holds an EmgPersistentState: "EMGP"
        VERSION = 3U,           //!< Changed whenever the layout or meaning of a field changes
        NO_TEST = 0U,           //!< Value of lastTestNum / nextTestNum meaning "none"
        MAX_VERBOSITY = 2U      //!< Highest verbosity level
    };

    // Fields below are covered by the CRC; crc is stored first so the covered
    // region is contiguous.
    U32 crc;                                              //!< CRC-32 of every byte after this field
    U32 magic;                                            //!< MAGIC
    U32 version;                                          //!< VERSION
    U32 nextSuiteLine;                                    //!< 1-based control file line of the next suite; 0 ends the run
    U32 nextTestNum;                                      //!< test number to run next
    U32 lastSuiteLine;                                    //!< suite line of the test that last ran
    U32 lastTestNum;                                      //!< test number that last ran
    U32 resetExpected;                                    //!< nonzero if a test declared that a reset is expected
    U32 runInProgress;                                    //!< nonzero while a run is under way
    U32 autoStart;                                        //!< nonzero if EMG starts a run by itself
    U32 verbosity;                                        //!< run log detail, 0 to MAX_VERBOSITY
    U32 logEnabled;                                       //!< nonzero if EMG writes a log file for each run
    U32 logRunSeconds;                                    //!< time of the run in progress, which names its log file
    U32 numFatals;                                        //!< FATAL ids saved, at most EmgCfg::MAX_FATALS_SAVED
    U32 fatalTail;                                        //!< index of the newest saved FATAL
    U32 fatalIds[Svc::EmgCfg::MAX_FATALS_SAVED];          //!< saved FATAL event ids, a ring
    U32 checksExecuted[EMG_CHECK_CATEGORY_COUNT];         //!< checks executed, per category
    U32 checksFailed[EMG_CHECK_CATEGORY_COUNT];           //!< checks failed, per category
    U32 testsRun;                                         //!< tests run in the current run
    U32 testsPassed;                                      //!< tests that passed in the current run
    U32 testsFailed;                                      //!< tests that failed in the current run

    //! Put every field in its cold-start value and set the CRC
    void initialize();

    //! Zero the check counts and test counts, as at the start of a run
    void clearRunCounts();

    //! Checks failed, summed over every category
    U32 totalFailed() const;

    //! Checks executed, summed over every category
    U32 totalExecuted() const;

    //! Compute the CRC-32 over every byte after the crc field
    U32 computeCrc() const;

    //! Store the CRC for the current contents; call after any change
    void updateCrc();

    //! True if magic, version and CRC are correct
    bool isIntact() const;

    //! True if every field is within its legal range
    //!
    //! The CRC only shows the bytes are what was last written. This shows they
    //! are also usable: counts and indices that are later used as array
    //! bounds are checked here and again where they are used.
    bool isInRange() const;
};

}  // namespace Svc

#endif
