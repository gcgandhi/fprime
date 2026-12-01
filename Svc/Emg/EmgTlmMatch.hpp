// ======================================================================
// \title  EmgTlmMatch.hpp
// \brief  Ways a test can compare a telemetry value, and decoding of one
// ======================================================================

#ifndef Svc_EmgTlmMatch_HPP
#define Svc_EmgTlmMatch_HPP

#include <Fw/FPrimeBasicTypes.hpp>
#include <Fw/Tlm/TlmBuffer.hpp>

namespace Svc {

//! Decode a serialized telemetry value as T
//!
//! Telemetry carries no type, so the only check possible is that the serialized size is exactly the size of T.
//! Types of the same size, such as U32, I32 and F32, cannot be told apart.
//!
//! \return true if buffer holds exactly one T, which is then stored in value
template <typename T>
bool emgDecodeTlm(Fw::TlmBuffer& buffer, T& value) {
    if (static_cast<FwSizeType>(buffer.getSize()) != static_cast<FwSizeType>(sizeof(T))) {
        return false;
    }
    buffer.resetDeser();
    return buffer.deserializeTo(value) == Fw::FW_SERIALIZE_OK;
}

//! Matches a value equal to the expected one
template <typename T>
struct EmgTlmExact {
    T expected;
    bool operator()(T actual) const { return actual == this->expected; }
};

//! Matches when the bits selected by mask are equal; for integer types
template <typename T>
struct EmgTlmMasked {
    T expected;
    T mask;
    bool operator()(T actual) const { return (actual & this->mask) == (this->expected & this->mask); }
};

//! Matches when the value is within tolerance of the expected one; for floating-point types
//!
//! A NaN never matches. A negative tolerance never matches.
template <typename T>
struct EmgTlmNear {
    T expected;
    T tolerance;
    bool operator()(T actual) const {
        const T difference = (actual > this->expected) ? (actual - this->expected) : (this->expected - actual);
        return difference <= this->tolerance;
    }
};

}  // namespace Svc

#endif
