// ======================================================================
// \title  EmgLog.hpp
// \brief  Appends timestamped lines to a run's log file, bounded in size and never fatal to a test
// ======================================================================

#ifndef Svc_EmgLog_HPP
#define Svc_EmgLog_HPP

#include <Fw/FPrimeBasicTypes.hpp>
#include <Fw/Time/Time.hpp>
#include <Os/File.hpp>
#include <config/FppConstantsAc.hpp>

namespace Svc {

//! What happened when the log was opened or written
enum class EmgLogStatus : U8 {
    OK,                //!< done
    PATH_TOO_LONG,     //!< the directory and file name do not fit in a path
    DIRECTORY_FAILED,  //!< the directory could not be created
    OPEN_FAILED,       //!< the file could not be opened
    NOT_OPEN,          //!< nothing is open to write to
    WRITE_FAILED,      //!< a write failed; the log is closed
    FULL,              //!< the file reached EmgCfg::MAX_LOG_BYTES; the "log full" line was written in this line's place
    DROPPED            //!< the file is full and the line was dropped; reported once, by FULL, not again
};

//! One log file, written a line at a time
//!
//! Each line is "<seconds>.<microseconds> <text>" and is flushed as it is written, so a test that resets the system
//! does not lose the lines before it. A line longer than EmgCfg::MAX_LOG_LINE is cut and ends in "...". Once the file
//! holds EmgCfg::MAX_LOG_BYTES a single "log full" line is written and every later line is dropped. A failure never
//! stops anything but the log.
//!
//! Not thread-safe: the runner and the tests that write to it all run on EMG's own thread, and no port handler that
//! runs on a sender's thread writes to it.
class EmgLog {
  public:
    EmgLog();
    ~EmgLog();

    EmgLog(const EmgLog&) = delete;
    EmgLog& operator=(const EmgLog&) = delete;

    //! The path of a run's log: "<directory>/emg_<runSeconds>.log"; false if it does not fit in size bytes
    static bool pathFor(const char* directory, U32 runSeconds, char* path, FwSizeType size);

    //! Create the directory if needed and open the run's log for appending
    //!
    //! A log that already exists is appended to, so a run that resumes after a reset continues its file. Any file
    //! already open is closed first.
    EmgLogStatus open(const char* directory, U32 runSeconds);

    //! Open a file by its full path for appending; open() calls this once it has the path
    EmgLogStatus openPath(const char* path);

    //! Write one line; text must not contain a newline
    EmgLogStatus write(const Fw::Time& time, const char* text);

    //! Close the file; safe when nothing is open
    void close();

    bool isOpen() const;

    //! Bytes in the file, counting what it held when it was opened
    FwSizeType bytesWritten() const;

  private:
    Os::File m_file;
    bool m_open;
    bool m_full;               //!< the "log full" line has been written
    FwSizeType m_bytes;        //!< bytes in the file
};

}  // namespace Svc

#endif
