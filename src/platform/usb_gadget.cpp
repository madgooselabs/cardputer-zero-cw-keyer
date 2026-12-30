#include "usb_gadget.h"

#if !(defined(USE_DESKTOP) && USE_DESKTOP)

#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <ctime>
#include <cctype>
#include <cstring>

namespace platform {

static const long long kTimeoutMs = 20000;   // helper must finish within 20 s

static long long now_ms() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static std::string to_lower(std::string s) {
  for (char& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

UsbGadget::~UsbGadget() { cancel(); }

bool UsbGadget::up() const {
  // A node present means the gadget is bound. Either one is enough (they appear
  // together; checking both would miss a brief window while the 2nd settles).
  return ::access(hidg_.c_str(), F_OK) == 0 || ::access(ttygs_.c_str(), F_OK) == 0;
}

bool UsbGadget::busy() const { return pid_ > 0; }

void UsbGadget::reset() {
  if (out_fd_ >= 0) { ::close(out_fd_); out_fd_ = -1; }
  pid_ = -1;
  buf_.clear();
}

bool UsbGadget::begin(const char* action, const std::string& password) {
  if (pid_ > 0) return false;          // a job is already running
  interactive_ = !password.empty();

  int inpipe[2]  = {-1, -1};
  int outpipe[2] = {-1, -1};
  if (interactive_ && pipe(inpipe) != 0) return false;
  if (pipe(outpipe) != 0) {
    if (interactive_) { ::close(inpipe[0]); ::close(inpipe[1]); }
    return false;
  }

  pid_t pid = fork();
  if (pid < 0) {
    if (interactive_) { ::close(inpipe[0]); ::close(inpipe[1]); }
    ::close(outpipe[0]); ::close(outpipe[1]);
    return false;
  }

  if (pid == 0) {
    // ---- child: merge stdout+stderr into outpipe, exec sudo ----
    if (interactive_) dup2(inpipe[0], 0);
    else { int dn = ::open("/dev/null", O_RDONLY); if (dn >= 0) dup2(dn, 0); }
    dup2(outpipe[1], 1);
    dup2(outpipe[1], 2);
    if (interactive_) { ::close(inpipe[0]); ::close(inpipe[1]); }
    ::close(outpipe[0]); ::close(outpipe[1]);

    if (interactive_) {
      const char* av[] = {"sudo", "-S", "-k", "-p", "", helper_.c_str(), action, nullptr};
      execvp("sudo", const_cast<char* const*>(av));
    } else {
      const char* av[] = {"sudo", "-n", "-k", helper_.c_str(), action, nullptr};
      execvp("sudo", const_cast<char* const*>(av));
    }
    const char* m = "exec-sudo-failed\n";
    ssize_t n = ::write(2, m, std::strlen(m)); (void)n;
    _exit(127);
  }

  // ---- parent ----
  if (interactive_) {
    ::close(inpipe[0]);
    std::string pw = password + "\n";
    ssize_t n = ::write(inpipe[1], pw.data(), pw.size()); (void)n;
    ::close(inpipe[1]);
  }
  ::close(outpipe[1]);
  fcntl(outpipe[0], F_SETFL, O_NONBLOCK);   // never block the UI loop on a read
  out_fd_   = outpipe[0];
  pid_      = pid;
  buf_.clear();
  start_ms_ = now_ms();
  return true;
}

bool UsbGadget::poll(GadgetOutcome& out) {
  if (pid_ <= 0) return false;

  // Opportunistically drain whatever output is ready (non-blocking).
  char b[256];
  ssize_t r;
  while ((r = ::read(out_fd_, b, sizeof b)) > 0) buf_.append(b, (size_t)r);

  int status = 0;
  pid_t w = waitpid(pid_, &status, WNOHANG);
  if (w == 0) {
    // still running — enforce a timeout so a stuck helper can't wedge the app
    if (now_ms() - start_ms_ > kTimeoutMs) {
      cancel();
      out = {GadgetResult::Error, "timed out"};
      return true;
    }
    return false;
  }

  // reaped: drain any last bytes
  while ((r = ::read(out_fd_, b, sizeof b)) > 0) buf_.append(b, (size_t)r);
  const int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  const bool interactive = interactive_;
  std::string output = buf_;
  reset();
  out = classify(code, output, interactive);
  return true;
}

void UsbGadget::cancel() {
  if (pid_ > 0) {
    kill(pid_, SIGTERM);
    int status = 0;
    for (int i = 0; i < 20; ++i) {           // reap, ~1s grace, then SIGKILL
      if (waitpid(pid_, &status, WNOHANG) != 0) break;
      struct timespec ts{0, 50 * 1000 * 1000};
      nanosleep(&ts, nullptr);
      if (i == 10) kill(pid_, SIGKILL);
    }
  }
  reset();
}

GadgetOutcome UsbGadget::classify(int code, const std::string& output, bool interactive) const {
  if (code == 0) return {GadgetResult::Ok, ""};

  const std::string e = to_lower(output);
  if (e.find("exec-sudo-failed") != std::string::npos ||
      e.find("command not found") != std::string::npos)
    return {GadgetResult::Error, "sudo is not installed"};
  if (!interactive && (e.find("password is required")    != std::string::npos ||
                       e.find("a password")              != std::string::npos ||
                       e.find("no password was provided") != std::string::npos))
    return {GadgetResult::NeedPassword, ""};
  if (e.find("try again") != std::string::npos ||
      e.find("sorry")     != std::string::npos ||
      e.find("incorrect") != std::string::npos)
    return {GadgetResult::Error, "Wrong password"};
  if (e.find("not allowed") != std::string::npos ||
      e.find("sudoers")     != std::string::npos)
    return {GadgetResult::Error, "This user may not use sudo"};
  if (interactive && e.find("password") != std::string::npos)
    return {GadgetResult::Error, "Wrong password"};

  // Fall back to the helper's own last non-empty line (e.g. "no UDC found").
  std::string msg = output;
  while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r' || msg.back() == ' '))
    msg.pop_back();
  auto nl = msg.find_last_of('\n');
  if (nl != std::string::npos) msg = msg.substr(nl + 1);
  if (msg.empty()) msg = "gadget setup failed";
  return {GadgetResult::Error, msg};
}

}  // namespace platform

#else  // desktop preview: no gadget; begin() completes Ok on the next poll()

namespace platform {
UsbGadget::~UsbGadget() {}
bool UsbGadget::up() const { return true; }
bool UsbGadget::busy() const { return pid_ > 0; }
void UsbGadget::reset() { pid_ = -1; }
bool UsbGadget::begin(const char*, const std::string&) { pid_ = 1; return true; }
bool UsbGadget::poll(GadgetOutcome& out) { if (pid_ <= 0) return false; reset(); out = {GadgetResult::Ok, ""}; return true; }
void UsbGadget::cancel() { reset(); }
GadgetOutcome UsbGadget::classify(int, const std::string&, bool) const { return {GadgetResult::Ok, ""}; }
}  // namespace platform

#endif
