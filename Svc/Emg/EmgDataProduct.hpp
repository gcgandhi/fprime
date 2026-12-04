// ======================================================================
// \title  EmgDataProduct.hpp
// \brief  Finds a data product file and reads its records in chunks, without holding the product in memory
//
// A data product on disk is a header, a hash of the header, the data, and a hash of the data (Fw::DpContainer). EMG
// never reads the whole file into memory. It reads and checks the header, then reads the data a chunk at a time as a
// test steps through it, feeding each chunk to a running hash. The hash of the data is therefore known to be good only
// when the last byte has been read.
// ======================================================================

#ifndef Svc_EmgDataProduct_HPP
#define Svc_EmgDataProduct_HPP

#include <Fw/FPrimeBasicTypes.hpp>
#include <Fw/Time/Time.hpp>
#include <Os/File.hpp>
#include <Utils/Hash/Hash.hpp>
#include <config/FppConstantsAc.hpp>

namespace Svc {

//! Why a product could not be found or opened
enum class EmgDpStatus : U8 {
    OK,               //!< done
    NOT_FOUND,        //!< no product with that id and time in the directory
    TOO_MANY_FILES,   //!< the directory holds more candidate files than EmgCfg::MAX_DP_FILES_SCANNED
    DIRECTORY_ERROR,  //!< the directory could not be read
    OPEN_FAILED,      //!< the file could not be opened
    SHORT_FILE,       //!< the file ends before the header, or before the data size the header states
    TOO_LARGE,        //!< the product is larger than EmgCfg::MAX_DP_BYTES
    BAD_HEADER_HASH,  //!< the stored hash of the header is not the hash of the header
    BAD_HEADER,       //!< the header does not parse as a data product
    NAME_MISMATCH,    //!< the file name and the header disagree about the id or the time
    BAD_DATA_HASH,    //!< the stored hash of the data is not the hash of the data
    PAST_END,         //!< a read or skip went past the end of the data
    READ_FAILED       //!< a read from the file failed
};

//! A data product found in a directory
struct EmgDpFile {
    char path[Svc::EmgCfg::MAX_PATH_LEN];  //!< full path of the file
    FwDpIdType id;                         //!< id from the file name
    U32 seconds;                           //!< seconds from the file name
    U32 microseconds;                      //!< microseconds from the file name

    EmgDpFile();
};

//! Look in a directory for a product
//!
//! \param directory  directory to search
//! \param id         product id
//! \param notBefore  oldest acceptable time; a product from before it is ignored
//! \param found      the newest matching product, when the result is OK
EmgDpStatus emgFindDataProduct(const char* directory, FwDpIdType id, const Fw::Time& notBefore, EmgDpFile& found);

//! Reads the records of one data product, a chunk at a time
//!
//! open() validates the header. The data is then read through the read and skip functions, which check every read
//! against the data size the header states. finish() checks the hash of the data and is called when the last byte has
//! been read; it can only pass if every byte was read or skipped.
class EmgDpReader {
  public:
    EmgDpReader();
    ~EmgDpReader();

    EmgDpReader(const EmgDpReader&) = delete;
    EmgDpReader& operator=(const EmgDpReader&) = delete;

    //! Open a product and check its header
    //!
    //! A file already open is closed first. On any result but OK the reader is closed.
    EmgDpStatus open(const EmgDpFile& file);

    //! Close the file; safe when nothing is open
    void close();

    bool isOpen() const;

    // ---- header, valid after a successful open() ----
    FwDpIdType id() const;
    U32 priority() const;
    Fw::Time timeTag() const;
    //! Bytes of data the header states
    FwSizeType dataSize() const;
    //! Bytes of data not yet read or skipped
    FwSizeType remaining() const;

    // ---- data ----
    //! Read the next sizeof(T)-byte value as a big-endian integer or float; false if it would pass the end of the data
    EmgDpStatus readU8(U8& value);
    EmgDpStatus readU16(U16& value);
    EmgDpStatus readU32(U32& value);
    EmgDpStatus readU64(U64& value);
    EmgDpStatus readF32(F32& value);
    EmgDpStatus readF64(F64& value);
    //! Read size bytes into buffer
    EmgDpStatus readBytes(U8* buffer, FwSizeType size);
    //! Pass over size bytes, which still count toward the hash
    EmgDpStatus skip(FwSizeType size);

    //! Check the hash of the data
    //!
    //! Reads and hashes anything not yet read, so it also serves a test that wants only the check. After it, nothing
    //! remains to read. BAD_DATA_HASH if the stored hash differs.
    EmgDpStatus finish();

  private:
    //! Read exactly size bytes from the file at the current position, feeding them to the hash
    EmgDpStatus take(U8* destination, FwSizeType size);

    Os::File m_file;
    bool m_open;
    FwDpIdType m_id;
    U32 m_priority;
    Fw::Time m_time;
    FwSizeType m_dataSize;
    FwSizeType m_consumed;                    //!< data bytes read or skipped so far
    Utils::Hash m_hash;                       //!< running hash of the data bytes consumed
    U8 m_storedHash[HASH_DIGEST_LENGTH];      //!< hash of the data, read from the end of the file at open()
    U8 m_chunk[Svc::EmgCfg::DP_CHUNK_BYTES];  //!< the only buffer sized by a product
};

}  // namespace Svc

#endif
