// ======================================================================
// \title  EmgCmdTracker.cpp
// \brief  Holds the one command a test is waiting on and the response that answers it
// ======================================================================

#include <Svc/Emg/EmgCmdTracker.hpp>

namespace Svc {

EmgCmdTracker::EmgCmdTracker()
    : m_armed(false),
      m_received(false),
      m_context(0),
      m_opcode(0),
      m_response(Fw::CmdResponse::OK),
      m_unmatched(0),
      m_lock() {}

void EmgCmdTracker::arm(U32 context, FwOpcodeType opcode) {
    Os::ScopeLock lock(this->m_lock);
    this->m_armed = true;
    this->m_received = false;
    this->m_context = context;
    this->m_opcode = opcode;
}

void EmgCmdTracker::disarm() {
    Os::ScopeLock lock(this->m_lock);
    this->m_armed = false;
    this->m_received = false;
}

bool EmgCmdTracker::offer(U32 context, FwOpcodeType opcode, Fw::CmdResponse response) {
    Os::ScopeLock lock(this->m_lock);
    // A second answer to the same command would replace the first, so only the first is kept
    const bool answers = this->m_armed && !this->m_received && (context == this->m_context) &&
                         (opcode == this->m_opcode);
    if (!answers) {
        this->m_unmatched++;
        return false;
    }
    this->m_response = response;
    this->m_received = true;
    return true;
}

bool EmgCmdTracker::take(Fw::CmdResponse& response) {
    Os::ScopeLock lock(this->m_lock);
    if (!this->m_received) {
        return false;
    }
    response = this->m_response;
    // The command has been answered, so it is no longer waited on: a repeat of the answer must not look like a
    // fresh one for the same command
    this->m_received = false;
    this->m_armed = false;
    return true;
}

U32 EmgCmdTracker::unmatched() const {
    Os::ScopeLock lock(this->m_lock);
    return this->m_unmatched;
}

}  // namespace Svc
