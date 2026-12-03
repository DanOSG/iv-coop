#pragma once
namespace ivc::session_pause {
// Match the frontend's native multiplayer timer lifecycle only. A menu opened
// without saving timer state MUST NOT restore an old timer after a disconnect.
class FrontendTimerLease {
 public:
  bool open(bool native_network, bool session_active) {
    if (!native_network && session_active) bypassed_ = true;
    return native_network || bypassed_;
  }
  bool close(bool native_network) {
    const bool bypassed = bypassed_;
    bypassed_ = false;
    return native_network || bypassed;
  }
  bool bypassed() const { return bypassed_; }
 private:
  bool bypassed_ = false;
};
} // namespace ivc::session_pause
