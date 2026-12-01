// ======================================================================
// \title  EmgCmdTracker.hpp
// \brief  Holds the one command a test is waiting on and the response that answers it
// ======================================================================

#ifndef Svc_EmgCmdTracker_HPP
#define Svc_EmgCmdTracker_HPP

#include <Fw/Cmd/CmdResponseEnumAc.hpp>
#include <Fw/FPrimeBasicTypes.hpp>
#include <Os/Mutex.hpp>

namespace Svc {

//! Matches a command response to the command a test sent
//!
//! A test sends one command at a time and waits for its answer, so one record is enough. The response arrives on
//! the sender's thread (the command dispatcher's) while the test polls on EMG's thread, so every access takes the
//! lock.
//!
//! A response is matched on both the context and the opcode. The context is unique to each send, so a late answer
//! to a command that already timed out is not mistaken for the answer to the next one.
class EmgCmdTracker {
  public:
    EmgCmdTracker();

    EmgCmdTracker(const EmgCmdTracker&) = delete;
    EmgCmdTracker& operator=(const EmgCmdTracker&) = delete;

    //! Start waiting for a response to (context, opcode), discarding anything earlier
    void arm(U32 context, FwOpcodeType opcode);

    //! Stop waiting. A response that arrives afterwards is ignored.
    void disarm();

    //! Offer a response; recorded only if it answers the command armed
    //! \return true if it was recorded
    bool offer(U32 context, FwOpcodeType opcode, Fw::CmdResponse response);

    //! Take the recorded response if there is one, which also ends the wait for that command
    //! \return true if a response was waiting, which is then stored in response and cleared
    bool take(Fw::CmdResponse& response);

    //! Responses offered that answered nothing armed, since construction
    U32 unmatched() const;

  private:
    bool m_armed;                 //!< a command is being waited on
    bool m_received;              //!< its response has arrived
    U32 m_context;                //!< context of the command waited on
    FwOpcodeType m_opcode;        //!< opcode of the command waited on
    Fw::CmdResponse m_response;   //!< the response, once received
    U32 m_unmatched;              //!< responses that answered nothing
    mutable Os::Mutex m_lock;
};

}  // namespace Svc

#endif
