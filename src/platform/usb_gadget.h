// usb_gadget.h — bring the CardputerZero USB gadget up/down WITHOUT the app
// being privileged, and WITHOUT blocking the UI thread.
//
// Creating the configfs gadget (modprobe libcomposite, writing under
// /sys/kernel/config/usb_gadget, binding the UDC, chmod-ing the nodes) needs
// real root. The CardputerZero app store rejects any bundled root systemd
// service, so — following the Mountable app's pattern — the unprivileged app
// escalates a shipped helper script on demand via `sudo`, feeding the device
// password (typed in-app) on sudo's stdin (`-S -k`). An empty password first
// tries passwordless sudo (`-n`); if that reports a password is required, the
// caller prompts and runs again.
//
// The helper can take several seconds (it waits for the UDC and stops the adb
// gadget), so the job runs ASYNCHRONOUSLY: begin() forks and returns, poll()
// is called each UI tick and reports completion. The UI never freezes.
#pragma once

#include <string>
#include <utility>

namespace platform {

enum class GadgetResult { Ok, NeedPassword, Error };

struct GadgetOutcome {
  GadgetResult result;
  std::string  message;   // human-readable reason when result == Error
};

class UsbGadget {
 public:
  UsbGadget(std::string helper, std::string hidg, std::string ttygs)
      : helper_(std::move(helper)), hidg_(std::move(hidg)), ttygs_(std::move(ttygs)) {}
  ~UsbGadget();

  bool up() const;               // is the gadget active? (a node is present)
  bool busy() const;             // is a helper job currently running?

  // Start "<helper> up" / "<helper> down" through sudo. password empty => try
  // passwordless (sudo -n); non-empty => sudo -S with the password on stdin.
  // Returns false if the job could not be spawned (a prior job is still busy,
  // or fork/pipe failed).
  bool begin(const char* action, const std::string& password);

  // Non-blocking: if the running job has finished (or timed out), fills `out`
  // and returns true; otherwise returns false. Call every UI tick while busy.
  bool poll(GadgetOutcome& out);

  void cancel();                 // kill a running job (e.g. user pressed Esc)

  const std::string& helper() const { return helper_; }

 private:
  GadgetOutcome classify(int code, const std::string& output, bool interactive) const;
  void reset();

  std::string helper_, hidg_, ttygs_;
  int         pid_        = -1;    // >0 while a job runs
  int         out_fd_     = -1;    // merged stdout+stderr (non-blocking)
  bool        interactive_ = false;
  std::string buf_;                // accumulated helper output
  long long   start_ms_   = 0;
};

}  // namespace platform
