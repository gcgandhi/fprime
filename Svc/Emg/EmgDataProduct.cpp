// ======================================================================
// \title  EmgDataProduct.cpp
// \brief  Finds a data product file and reads its records in chunks, without holding the product in memory
// ======================================================================

#include <Fw/Buffer/Buffer.hpp>
#include <Fw/Dp/DpContainer.hpp>
#include <Fw/Types/Assert.hpp>
#include <Os/Directory.hpp>
#include <Svc/Emg/EmgDataProduct.hpp>
#include <cinttypes>
#include <config/DpCfg.hpp>
#include <cstdio>
#include <cstring>
#include <limits>
#include <type_traits>

namespace Svc {

namespace {

constexpr FwSizeType HEADER_BYTES = Fw::DpContainer::HEADER_HASH_OFFSET + HASH_DIGEST_LENGTH;
constexpr FwSizeType CHUNK = static_cast<FwSizeType>(Svc::EmgCfg::DP_CHUNK_BYTES);
constexpr FwSizeType PATH_SIZE = static_cast<FwSizeType>(Svc::EmgCfg::MAX_PATH_LEN);
// The size limit is a 64-bit number in the configuration, so it must fit the size type on this platform
static_assert(sizeof(FwSizeType) >= sizeof(U32), "FwSizeType must hold at least 32 bits");

//! The limit on a product's file size, as the size type: the configured limit, or what the type can hold
constexpr FwSizeType maxProductBytes() {
    return (static_cast<U64>(Svc::EmgCfg::MAX_DP_BYTES) > static_cast<U64>(~static_cast<FwSizeType>(0)))
               ? ~static_cast<FwSizeType>(0)
               : static_cast<FwSizeType>(Svc::EmgCfg::MAX_DP_BYTES);
}

//! DP_FILENAME_FORMAT writes each field with at least this many digits
constexpr FwSizeType MIN_DIGITS = 8;

//! The number of decimal digits in the largest value of an unsigned type
constexpr FwSizeType digitsIn(U64 largest) {
    return (largest < 10U) ? 1U : (1U + digitsIn(largest / 10U));
}

// The format prints the product id as FwDpIdType and the two times as U32 (PRIu32), so those are the widths a name can
// have. A project that changes FwIdType changes the id's width, and the parser follows it from the type; the times are
// fixed by the format, and this fails to compile if Fw::Time stops returning a U32 for them.
static_assert(std::is_same<decltype(Fw::Time().getSeconds()), U32>::value, "the time in a name is a U32");
static_assert(std::is_same<decltype(Fw::Time().getUSeconds()), U32>::value, "the time in a name is a U32");
static_assert(std::is_unsigned<FwDpIdType>::value, "a product id is unsigned");
constexpr U64 ID_MAX = static_cast<U64>(std::numeric_limits<FwDpIdType>::max());
constexpr U64 TIME_MAX = static_cast<U64>(std::numeric_limits<U32>::max());
constexpr FwSizeType ID_DIGITS = (digitsIn(ID_MAX) > MIN_DIGITS) ? digitsIn(ID_MAX) : MIN_DIGITS;
constexpr FwSizeType TIME_DIGITS = digitsIn(TIME_MAX);

//! Read the decimal digits at name[start...], stopping at length or at the first character that is not a digit
//!
//! False if there are fewer than MIN_DIGITS, or if the value is above largest. On success, end is the index of the
//! character that stopped the digits.
bool parseNumber(const char* name, FwSizeType start, FwSizeType length, U64 largest, U64& value, FwSizeType& end) {
    U64 result = 0;
    FwSizeType i = start;
    while ((i < length) && (name[i] >= '0') && (name[i] <= '9')) {
        const U64 digit = static_cast<U64>(name[i] - '0');
        // Checked before it grows, so a long run of digits can never wrap the accumulator, whatever its width
        if (result > ((largest - digit) / 10U)) {
            return false;
        }
        result = (result * 10U) + digit;
        i++;
    }
    // A shorter field is not one DP_FILENAME_FORMAT wrote
    if ((i - start) < MIN_DIGITS) {
        return false;
    }
    value = result;
    end = i;
    return true;
}

//! Parse "Dp_<id>_<sec>_<usec>.fdp"; false if the name is not of that form
//!
//! DP_FILENAME_FORMAT pads each field to a minimum of 8 digits and does not cut a longer one, so each field is read to
//! its '_' and checked to fit its type.
bool parseName(const char* name, FwDpIdType& id, U32& seconds, U32& microseconds) {
    constexpr FwSizeType PREFIX = 3;
    constexpr FwSizeType EXT_LENGTH = 4;
    constexpr FwSizeType SEPARATORS = 2;
    constexpr FwSizeType MIN_LENGTH = PREFIX + (3 * MIN_DIGITS) + SEPARATORS + EXT_LENGTH;
    constexpr FwSizeType MAX_LENGTH = PREFIX + ID_DIGITS + (2 * TIME_DIGITS) + SEPARATORS + EXT_LENGTH;
    const FwSizeType length = ::strnlen(name, MAX_LENGTH + 1);
    if ((length < MIN_LENGTH) || (length > MAX_LENGTH)) {
        return false;
    }
    if ((::strncmp(name, "Dp_", PREFIX) != 0) || (::strcmp(&name[length - EXT_LENGTH], DP_EXT) != 0)) {
        return false;
    }
    const FwSizeType digitsEnd = length - EXT_LENGTH;
    U64 idValue = 0;
    U64 secondsValue = 0;
    U64 microsecondsValue = 0;
    FwSizeType end = 0;
    if (!parseNumber(name, PREFIX, digitsEnd, ID_MAX, idValue, end) || (end >= digitsEnd) || (name[end] != '_')) {
        return false;
    }
    if (!parseNumber(name, end + 1, digitsEnd, TIME_MAX, secondsValue, end) || (end >= digitsEnd) ||
        (name[end] != '_')) {
        return false;
    }
    // The last field must end exactly where the extension begins
    if (!parseNumber(name, end + 1, digitsEnd, TIME_MAX, microsecondsValue, end) || (end != digitsEnd)) {
        return false;
    }
    id = static_cast<FwDpIdType>(idValue);
    seconds = static_cast<U32>(secondsValue);
    microseconds = static_cast<U32>(microsecondsValue);
    return true;
}

//! True if (seconds, microseconds) is at or after notBefore
bool atOrAfter(U32 seconds, U32 microseconds, const Fw::Time& notBefore) {
    if (seconds != notBefore.getSeconds()) {
        return seconds > notBefore.getSeconds();
    }
    return microseconds >= notBefore.getUSeconds();
}

//! True if (a) is later than (b)
bool later(U32 secondsA, U32 microsecondsA, U32 secondsB, U32 microsecondsB) {
    if (secondsA != secondsB) {
        return secondsA > secondsB;
    }
    return microsecondsA > microsecondsB;
}

}  // namespace

EmgDpFile::EmgDpFile() : path(), id(0), seconds(0), microseconds(0) {}

EmgDpStatus emgFindDataProduct(const char* directory, FwDpIdType id, const Fw::Time& notBefore, EmgDpFile& found) {
    FW_ASSERT(directory != nullptr);
    found = EmgDpFile();

    Os::Directory dir;
    if (dir.open(directory, Os::Directory::READ) != Os::Directory::OP_OK) {
        return EmgDpStatus::DIRECTORY_ERROR;
    }

    bool haveBest = false;
    U32 bestSeconds = 0;
    U32 bestMicroseconds = 0;
    char bestName[Svc::EmgCfg::MAX_PATH_LEN] = {};
    EmgDpStatus result = EmgDpStatus::NOT_FOUND;
    // Bounded by the configured number of files examined, so a directory full of other files cannot hold a test
    for (FwSizeType examined = 0; examined < static_cast<FwSizeType>(Svc::EmgCfg::MAX_DP_FILES_SCANNED) + 1;
         examined++) {
        char name[Svc::EmgCfg::MAX_PATH_LEN];
        const Os::Directory::Status status = dir.read(name, sizeof(name));
        if (status == Os::Directory::NO_MORE_FILES) {
            break;
        }
        if (status != Os::Directory::OP_OK) {
            result = EmgDpStatus::DIRECTORY_ERROR;
            haveBest = false;
            break;
        }
        if (examined >= static_cast<FwSizeType>(Svc::EmgCfg::MAX_DP_FILES_SCANNED)) {
            // One more entry than may be examined: the directory is too big to be sure the best one was seen
            result = EmgDpStatus::TOO_MANY_FILES;
            haveBest = false;
            break;
        }
        FwDpIdType nameId = 0;
        U32 seconds = 0;
        U32 microseconds = 0;
        if (!parseName(name, nameId, seconds, microseconds) || (nameId != id) ||
            !atOrAfter(seconds, microseconds, notBefore)) {
            continue;
        }
        if (!haveBest || later(seconds, microseconds, bestSeconds, bestMicroseconds)) {
            haveBest = true;
            bestSeconds = seconds;
            bestMicroseconds = microseconds;
            (void)::strncpy(bestName, name, sizeof(bestName) - 1);
        }
    }
    dir.close();

    if (!haveBest) {
        return result;
    }
    const int written = ::snprintf(found.path, sizeof(found.path), "%s/%s", directory, bestName);
    // A path that does not fit would be cut short and name another file
    if ((written < 0) || (static_cast<FwSizeType>(written) >= PATH_SIZE)) {
        found = EmgDpFile();
        return EmgDpStatus::DIRECTORY_ERROR;
    }
    found.id = id;
    found.seconds = bestSeconds;
    found.microseconds = bestMicroseconds;
    return EmgDpStatus::OK;
}

// ----------------------------------------------------------------------
// EmgDpReader
// ----------------------------------------------------------------------

EmgDpReader::EmgDpReader()
    : m_file(),
      m_open(false),
      m_id(0),
      m_priority(0),
      m_time(),
      m_dataSize(0),
      m_consumed(0),
      m_hash(),
      m_storedHash(),
      m_chunk() {}

EmgDpReader::~EmgDpReader() {
    this->close();
}

void EmgDpReader::close() {
    if (this->m_open) {
        this->m_file.close();
        this->m_open = false;
    }
}

bool EmgDpReader::isOpen() const {
    return this->m_open;
}

FwDpIdType EmgDpReader::id() const {
    return this->m_id;
}

U32 EmgDpReader::priority() const {
    return this->m_priority;
}

Fw::Time EmgDpReader::timeTag() const {
    return this->m_time;
}

FwSizeType EmgDpReader::dataSize() const {
    return this->m_dataSize;
}

FwSizeType EmgDpReader::remaining() const {
    // The consumed count never passes the data size: take() checks it before reading
    FW_ASSERT(this->m_consumed <= this->m_dataSize, static_cast<FwAssertArgType>(this->m_consumed),
              static_cast<FwAssertArgType>(this->m_dataSize));
    return this->m_dataSize - this->m_consumed;
}

EmgDpStatus EmgDpReader::open(const EmgDpFile& file) {
    this->close();
    this->m_id = 0;
    this->m_priority = 0;
    this->m_time = Fw::Time();
    this->m_dataSize = 0;
    this->m_consumed = 0;
    this->m_hash.init();
    (void)::memset(this->m_storedHash, 0, sizeof(this->m_storedHash));

    if (this->m_file.open(file.path, Os::File::OPEN_READ) != Os::File::OP_OK) {
        return EmgDpStatus::OPEN_FAILED;
    }
    this->m_open = true;

    FwSizeType fileSize = 0;
    if (this->m_file.size(fileSize) != Os::File::OP_OK) {
        this->close();
        return EmgDpStatus::READ_FAILED;
    }
    if (fileSize < Fw::DpContainer::MIN_PACKET_SIZE) {
        this->close();
        return EmgDpStatus::SHORT_FILE;
    }
    if (fileSize > maxProductBytes()) {
        this->close();
        return EmgDpStatus::TOO_LARGE;
    }

    // The header and its hash are read into the chunk buffer, which is larger than both
    static_assert(CHUNK >= HEADER_BYTES, "DP_CHUNK_BYTES must hold the header and its hash");
    FwSizeType size = HEADER_BYTES;
    if ((this->m_file.read(this->m_chunk, size, Os::File::WaitType::WAIT) != Os::File::OP_OK) ||
        (size != HEADER_BYTES)) {
        this->close();
        return EmgDpStatus::READ_FAILED;
    }

    // Fw::DpContainer checks and parses the header in a buffer; this buffer is the chunk, not a whole product. The
    // container asserts that a buffer can hold a product of zero length, so it is given one that can.
    U8 headerCopy[Fw::DpContainer::MIN_PACKET_SIZE];
    (void)::memset(headerCopy, 0, sizeof(headerCopy));
    (void)::memcpy(headerCopy, this->m_chunk, static_cast<size_t>(HEADER_BYTES));
    Fw::Buffer buffer(headerCopy, sizeof(headerCopy));
    Fw::DpContainer container(0, buffer);
    Utils::HashBuffer stored;
    Utils::HashBuffer computed;
    if (container.checkHeaderHash(stored, computed) != Fw::Success::SUCCESS) {
        this->close();
        return EmgDpStatus::BAD_HEADER_HASH;
    }
    if (container.deserializeHeader() != Fw::FW_SERIALIZE_OK) {
        this->close();
        return EmgDpStatus::BAD_HEADER;
    }
    this->m_id = container.getId();
    this->m_priority = container.getPriority();
    this->m_time = container.getTimeTag();
    this->m_dataSize = container.getDataSize();

    // The name and the header must agree, or the file was renamed or copied from another product
    if ((this->m_id != file.id) || (this->m_time.getSeconds() != file.seconds) ||
        (this->m_time.getUSeconds() != file.microseconds)) {
        this->close();
        return EmgDpStatus::NAME_MISMATCH;
    }

    // The file must be exactly header, hash, data, hash. Checked against the size the header states, with no overflow:
    // the data size is subtracted from the file size, not added to the overhead.
    const FwSizeType overhead = Fw::DpContainer::MIN_PACKET_SIZE;
    if ((this->m_dataSize > fileSize) || ((fileSize - this->m_dataSize) != overhead)) {
        this->close();
        return EmgDpStatus::SHORT_FILE;
    }

    // The stored hash of the data is the last HASH_DIGEST_LENGTH bytes of the file
    if (this->m_file.seek(static_cast<FwSignedSizeType>(fileSize - HASH_DIGEST_LENGTH), Os::File::ABSOLUTE) !=
        Os::File::OP_OK) {
        this->close();
        return EmgDpStatus::READ_FAILED;
    }
    FwSizeType hashSize = HASH_DIGEST_LENGTH;
    if ((this->m_file.read(this->m_storedHash, hashSize, Os::File::WaitType::WAIT) != Os::File::OP_OK) ||
        (hashSize != HASH_DIGEST_LENGTH)) {
        this->close();
        return EmgDpStatus::READ_FAILED;
    }
    // Back to the start of the data
    if (this->m_file.seek(static_cast<FwSignedSizeType>(Fw::DpContainer::DATA_OFFSET), Os::File::ABSOLUTE) !=
        Os::File::OP_OK) {
        this->close();
        return EmgDpStatus::READ_FAILED;
    }
    return EmgDpStatus::OK;
}

EmgDpStatus EmgDpReader::take(U8* destination, FwSizeType size) {
    FW_ASSERT(this->m_open);
    // A null destination means the bytes are read into the chunk buffer and discarded, as skip() and finish() do
    if (size > this->remaining()) {
        return EmgDpStatus::PAST_END;
    }
    FwSizeType done = 0;
    // Each pass reads at most one chunk, so the loop ends after ceil(size / CHUNK) passes
    while (done < size) {
        const FwSizeType want = ((size - done) < CHUNK) ? (size - done) : CHUNK;
        FwSizeType got = want;
        U8* const target = (destination != nullptr) ? &destination[done] : this->m_chunk;
        if ((this->m_file.read(target, got, Os::File::WaitType::WAIT) != Os::File::OP_OK) || (got != want)) {
            return EmgDpStatus::READ_FAILED;
        }
        this->m_hash.update(target, want);
        this->m_consumed += want;
        done += want;
    }
    return EmgDpStatus::OK;
}

EmgDpStatus EmgDpReader::readBytes(U8* buffer, FwSizeType size) {
    return this->take(buffer, size);
}

EmgDpStatus EmgDpReader::skip(FwSizeType size) {
    // The skipped bytes are read into the chunk buffer, because the hash must see every byte
    return this->take(nullptr, size);
}

EmgDpStatus EmgDpReader::readU8(U8& value) {
    U8 bytes[1];
    const EmgDpStatus status = this->take(bytes, sizeof(bytes));
    if (status == EmgDpStatus::OK) {
        value = bytes[0];
    }
    return status;
}

EmgDpStatus EmgDpReader::readU16(U16& value) {
    U8 bytes[2];
    const EmgDpStatus status = this->take(bytes, sizeof(bytes));
    if (status == EmgDpStatus::OK) {
        value = static_cast<U16>((static_cast<U16>(bytes[0]) << 8) | static_cast<U16>(bytes[1]));
    }
    return status;
}

EmgDpStatus EmgDpReader::readU32(U32& value) {
    U8 bytes[4];
    const EmgDpStatus status = this->take(bytes, sizeof(bytes));
    if (status == EmgDpStatus::OK) {
        value = (static_cast<U32>(bytes[0]) << 24) | (static_cast<U32>(bytes[1]) << 16) |
                (static_cast<U32>(bytes[2]) << 8) | static_cast<U32>(bytes[3]);
    }
    return status;
}

EmgDpStatus EmgDpReader::readU64(U64& value) {
    U8 bytes[8];
    const EmgDpStatus status = this->take(bytes, sizeof(bytes));
    if (status == EmgDpStatus::OK) {
        U64 result = 0;
        for (FwSizeType i = 0; i < sizeof(bytes); i++) {
            result = (result << 8) | static_cast<U64>(bytes[i]);
        }
        value = result;
    }
    return status;
}

EmgDpStatus EmgDpReader::readF32(F32& value) {
    U32 bits = 0;
    const EmgDpStatus status = this->readU32(bits);
    if (status == EmgDpStatus::OK) {
        // memcpy is the defined way to reinterpret the bits of an integer as a float
        static_assert(sizeof(F32) == sizeof(U32), "F32 must be 32 bits");
        (void)::memcpy(&value, &bits, sizeof(value));
    }
    return status;
}

EmgDpStatus EmgDpReader::readF64(F64& value) {
    U64 bits = 0;
    const EmgDpStatus status = this->readU64(bits);
    if (status == EmgDpStatus::OK) {
        static_assert(sizeof(F64) == sizeof(U64), "F64 must be 64 bits");
        (void)::memcpy(&value, &bits, sizeof(value));
    }
    return status;
}

EmgDpStatus EmgDpReader::finish() {
    FW_ASSERT(this->m_open);
    // Anything not yet read is read now, so the hash covers the whole data section
    const EmgDpStatus status = this->take(nullptr, this->remaining());
    if (status != EmgDpStatus::OK) {
        return status;
    }
    Utils::HashBuffer computed;
    this->m_hash.finalize(computed);
    const Utils::HashBuffer stored(this->m_storedHash, HASH_DIGEST_LENGTH);
    return (computed == stored) ? EmgDpStatus::OK : EmgDpStatus::BAD_DATA_HASH;
}

}  // namespace Svc
