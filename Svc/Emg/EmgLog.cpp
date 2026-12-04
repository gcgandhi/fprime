// ======================================================================
// \title  EmgLog.cpp
// \brief  Appends timestamped lines to a run's log file, bounded in size and never fatal to a test
// ======================================================================

#include <Fw/Types/Assert.hpp>
#include <Os/FileSystem.hpp>
#include <Svc/Emg/EmgLog.hpp>
#include <cstdio>
#include <cstring>

namespace Svc {

namespace {

constexpr FwSizeType LINE_SIZE = static_cast<FwSizeType>(Svc::EmgCfg::MAX_LOG_LINE);
constexpr FwSizeType MAX_BYTES = static_cast<FwSizeType>(Svc::EmgCfg::MAX_LOG_BYTES);
constexpr const char FULL_TEXT[] = "log full, later lines dropped\n";
// Room for the final line is kept back from the cap, so the file never exceeds it
constexpr FwSizeType FULL_RESERVE = sizeof(FULL_TEXT) - 1 + LINE_SIZE;
static_assert(MAX_BYTES > FULL_RESERVE, "MAX_LOG_BYTES must exceed one line plus the log full line");
static_assert(LINE_SIZE > 8, "MAX_LOG_LINE must hold a timestamp and a few characters");

}  // namespace

EmgLog::EmgLog() : m_file(), m_open(false), m_full(false), m_bytes(0), m_lock() {}

EmgLog::~EmgLog() {
    this->close();
}

bool EmgLog::pathFor(const char* directory, U32 runSeconds, char* path, FwSizeType size) {
    FW_ASSERT(directory != nullptr);
    FW_ASSERT(path != nullptr);
    FW_ASSERT(size > 0);
    const int written = ::snprintf(path, static_cast<size_t>(size), "%s/emg_%u.log", directory,
                                   static_cast<unsigned>(runSeconds));
    // A path that does not fit would be cut short and name another file
    return (written >= 0) && (static_cast<FwSizeType>(written) < size);
}

EmgLogStatus EmgLog::open(const char* directory, U32 runSeconds) {
    char path[Svc::EmgCfg::MAX_PATH_LEN];
    if (!pathFor(directory, runSeconds, path, sizeof(path))) {
        this->close();
        return EmgLogStatus::PATH_TOO_LONG;
    }
    const Os::FileSystem::Status status = Os::FileSystem::createDirectory(directory, false);
    if ((status != Os::FileSystem::OP_OK) && (status != Os::FileSystem::ALREADY_EXISTS)) {
        this->close();
        return EmgLogStatus::DIRECTORY_FAILED;
    }
    return this->openPath(path);
}

EmgLogStatus EmgLog::openPath(const char* path) {
    FW_ASSERT(path != nullptr);
    this->close();
    Os::ScopeLock lock(this->m_lock);
    if (this->m_file.open(path, Os::File::OPEN_APPEND) != Os::File::OP_OK) {
        return EmgLogStatus::OPEN_FAILED;
    }
    this->m_open = true;
    this->m_full = false;
    FwSizeType size = 0;
    // A size that cannot be read is taken as empty: the cap is a guard, and failing to open for it would lose the log
    if (this->m_file.size(size) != Os::File::OP_OK) {
        size = 0;
    }
    this->m_bytes = size;
    return EmgLogStatus::OK;
}

void EmgLog::close() {
    Os::ScopeLock lock(this->m_lock);
    if (this->m_open) {
        this->m_file.close();
        this->m_open = false;
    }
    this->m_full = false;
    this->m_bytes = 0;
}

bool EmgLog::isOpen() const {
    Os::ScopeLock lock(this->m_lock);
    return this->m_open;
}

FwSizeType EmgLog::bytesWritten() const {
    Os::ScopeLock lock(this->m_lock);
    return this->m_bytes;
}

EmgLogStatus EmgLog::write(const Fw::Time& time, const char* text) {
    FW_ASSERT(text != nullptr);
    Os::ScopeLock lock(this->m_lock);
    if (!this->m_open) {
        return EmgLogStatus::NOT_OPEN;
    }
    if (this->m_full) {
        return EmgLogStatus::DROPPED;
    }

    char line[Svc::EmgCfg::MAX_LOG_LINE];
    const int written = ::snprintf(line, sizeof(line), "%u.%06u %s", static_cast<unsigned>(time.getSeconds()),
                                   static_cast<unsigned>(time.getUSeconds()), text);
    FW_ASSERT(written >= 0, written);
    // One byte is kept for the newline. A line that was cut ends in "..." so the reader can tell.
    FwSizeType length = static_cast<FwSizeType>(written);
    if (length > LINE_SIZE - 2) {
        length = LINE_SIZE - 2;
        (void)::memcpy(&line[length - 3], "...", 3);
    }
    line[length] = '\n';
    length++;

    // Os::File writes bytes; char and U8 are both one byte, and a char array may be read as bytes
    const U8* bytes = reinterpret_cast<const U8*>(line);
    EmgLogStatus result = EmgLogStatus::OK;
    if (this->m_bytes + length > MAX_BYTES - FULL_RESERVE) {
        bytes = reinterpret_cast<const U8*>(FULL_TEXT);
        length = sizeof(FULL_TEXT) - 1;
        this->m_full = true;
        result = EmgLogStatus::FULL;
    }

    FwSizeType size = length;
    if ((this->m_file.write(bytes, size, Os::File::WaitType::WAIT) != Os::File::OP_OK) || (size != length) ||
        (this->m_file.flush() != Os::File::OP_OK)) {
        this->m_file.close();
        this->m_open = false;
        return EmgLogStatus::WRITE_FAILED;
    }
    this->m_bytes += length;
    return result;
}

}  // namespace Svc
