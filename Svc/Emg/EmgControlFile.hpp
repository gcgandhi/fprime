// ======================================================================
// \title  EmgControlFile.hpp
// \brief  Reads the test control file one test line at a time
// ======================================================================

#ifndef Svc_EmgControlFile_HPP
#define Svc_EmgControlFile_HPP

#include <Fw/FPrimeBasicTypes.hpp>
#include <Svc/Emg/EmgControlLine.hpp>

namespace Svc {

//! Why reading the control file did not produce a line
enum class EmgControlFileStatus : U8 {
    OK,              //!< a line was read
    NO_MORE_LINES,   //!< the line asked for is past the end of the file
    NOT_FOUND,       //!< the file does not exist
    OPEN_FAILED,     //!< the file exists but could not be opened or read
    BAD_LINE,        //!< the line could not be parsed; badLine says which
    TOO_LONG         //!< a line, or the file, is longer than the configured limits
};

//! Reads the Nth test line of a control file
//!
//! Lines are numbered from 1 and count only test lines, so blank lines and comments never shift a number. That
//! numbering is what is kept in persistent state to resume after a reset, so it must not depend on anything but
//! the file's content.
//!
//! The file is opened and closed on every call. Reading is infrequent (once per test) and it keeps no handle open
//! across a reset or while a suite runs.
class EmgControlFile {
  public:
    //! Longest line read, including the line ending
    enum : FwSizeType { MAX_LINE_BYTES = 256 };

    //! A control file with no path; exists() is false until a path is set
    EmgControlFile();

    EmgControlFile(const EmgControlFile&) = delete;
    EmgControlFile& operator=(const EmgControlFile&) = delete;

    //! Set the path of the control file; copied
    //! \return false, leaving the path empty, if it does not fit
    bool setPath(const char* path);

    //! True if a file exists at the path
    bool exists() const;

    //! Read the testLine-th test line
    //!
    //! \param testLine  1-based number among the test lines
    //! \param line      filled on OK
    //! \param fileLine  set to the physical line number read, for reporting; 0 if none
    EmgControlFileStatus read(U32 testLine, EmgControlLine& line, U32& fileLine) const;

    //! Count the test lines, for a file that parses
    //! \return OK, or why it could not be counted
    EmgControlFileStatus count(U32& testLines, U32& badFileLine) const;

  private:
    char m_path[Svc::EmgCfg::MAX_PATH_LEN];
};

}  // namespace Svc

#endif
