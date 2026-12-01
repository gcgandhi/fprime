// ======================================================================
// \title  EmgControlFile.cpp
// \brief  Reads the test control file one test line at a time
// ======================================================================

#include <Fw/Types/Assert.hpp>
#include <Os/File.hpp>
#include <Os/FileSystem.hpp>
#include <Svc/Emg/EmgControlFile.hpp>
#include <cstring>

namespace Svc {

namespace {
constexpr U32 MAX_LINES = static_cast<U32>(Svc::EmgCfg::MAX_CONTROL_LINES);

//! Read the next physical line, with its line ending left in place
//! \return OK with size 0 at the end of the file
EmgControlFileStatus readPhysicalLine(Os::File& file, U8* buffer, FwSizeType& size) {
    size = static_cast<FwSizeType>(EmgControlFile::MAX_LINE_BYTES);
    const Os::File::Status status = file.readline(buffer, size, Os::File::WaitType::WAIT);
    if (status == Os::File::Status::OP_OK) {
        return EmgControlFileStatus::OK;
    }
    // readline reports a line that does not fit, and a last line with no newline in a full buffer, the same way
    return EmgControlFileStatus::TOO_LONG;
}
}  // namespace

EmgControlFile::EmgControlFile() : m_path() {}

bool EmgControlFile::setPath(const char* path) {
    FW_ASSERT(path != nullptr);
    this->m_path[0] = '\0';
    const FwSizeType length = ::strnlen(path, sizeof(this->m_path));
    // A path that does not fit would be cut short and name another file, so it is refused and left empty
    if (length >= sizeof(this->m_path)) {
        return false;
    }
    (void)::memcpy(this->m_path, path, static_cast<size_t>(length));
    this->m_path[length] = '\0';
    return true;
}

bool EmgControlFile::exists() const {
    return (this->m_path[0] != '\0') && (Os::FileSystem::getPathType(this->m_path) == Os::FileSystem::PathType::FILE);
}

EmgControlFileStatus EmgControlFile::read(U32 testLine, EmgControlLine& line, U32& fileLine) const {
    fileLine = 0;
    if (testLine == 0U) {
        return EmgControlFileStatus::NO_MORE_LINES;  // test lines start at 1
    }
    if (!this->exists()) {
        return EmgControlFileStatus::NOT_FOUND;
    }
    Os::File file;
    if (file.open(this->m_path, Os::File::OPEN_READ) != Os::File::Status::OP_OK) {
        return EmgControlFileStatus::OPEN_FAILED;
    }

    EmgControlFileStatus result = EmgControlFileStatus::NO_MORE_LINES;
    U8 buffer[MAX_LINE_BYTES];
    U32 testLinesSeen = 0;
    // Bounded by the configured limit, so a file that never ends cannot hold EMG
    for (U32 physical = 1; physical <= MAX_LINES; physical++) {
        FwSizeType size = 0;
        const EmgControlFileStatus readStatus = readPhysicalLine(file, buffer, size);
        if (readStatus != EmgControlFileStatus::OK) {
            fileLine = physical;
            result = readStatus;
            break;
        }
        if (size == 0) {
            break;  // end of file
        }
        // reinterpret_cast: Os::File fills a U8 buffer and the parser takes text. U8 and char have the same size,
        // and char may alias any object, so reading the bytes as char is well defined.
        const char* const text = reinterpret_cast<const char*>(buffer);
        if (emgIsControlLineBlank(text, size)) {
            continue;
        }
        testLinesSeen++;
        if (testLinesSeen != testLine) {
            continue;
        }
        fileLine = physical;
        result = (emgParseControlLine(text, size, line) == EmgControlLineStatus::OK) ? EmgControlFileStatus::OK
                                                                                      : EmgControlFileStatus::BAD_LINE;
        break;
    }
    file.close();
    return result;
}

EmgControlFileStatus EmgControlFile::count(U32& testLines, U32& badFileLine) const {
    testLines = 0;
    badFileLine = 0;
    if (!this->exists()) {
        return EmgControlFileStatus::NOT_FOUND;
    }
    Os::File file;
    if (file.open(this->m_path, Os::File::OPEN_READ) != Os::File::Status::OP_OK) {
        return EmgControlFileStatus::OPEN_FAILED;
    }
    EmgControlFileStatus result = EmgControlFileStatus::OK;
    U8 buffer[MAX_LINE_BYTES];
    bool ended = false;
    // One more than the limit, so the end of a file of exactly MAX_LINES lines is seen and it is not mistaken for a
    // longer one
    for (U32 physical = 1; (physical <= (MAX_LINES + 1U)) && !ended; physical++) {
        FwSizeType size = 0;
        const EmgControlFileStatus readStatus = readPhysicalLine(file, buffer, size);
        if (readStatus != EmgControlFileStatus::OK) {
            badFileLine = physical;
            result = readStatus;
            break;
        }
        if (size == 0) {
            ended = true;
            continue;
        }
        // reinterpret_cast: same reason as in read(); U8 and char are the same size and char may alias any object.
        const char* const text = reinterpret_cast<const char*>(buffer);
        if (emgIsControlLineBlank(text, size)) {
            continue;
        }
        EmgControlLine parsed;
        if (emgParseControlLine(text, size, parsed) != EmgControlLineStatus::OK) {
            badFileLine = physical;
            result = EmgControlFileStatus::BAD_LINE;
            break;
        }
        testLines++;
    }
    // A file longer than the limit is refused rather than read in part: part of a plan is worse than none
    if ((result == EmgControlFileStatus::OK) && !ended) {
        result = EmgControlFileStatus::TOO_LONG;
    }
    file.close();
    return result;
}

}  // namespace Svc
