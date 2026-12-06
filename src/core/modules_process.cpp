// The only place external module processes are started: an argument list, no
// shell, a clean environment, one JSON line in and at most one line out.
#include "dlcore/modules.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0  // macOS: SO_NOSIGPIPE is set on the socket instead
#endif
#endif

namespace dlcore::modules {

namespace {

using Clock = std::chrono::steady_clock;
constexpr std::chrono::milliseconds kPollSlice{50};
constexpr std::array<const char*, 4> kEnvKeep{"PATH", "SystemRoot", "TEMP", "TMP"};

// Processes running at once across all modules.
class Permits {
public:
    bool acquire(const std::stop_token& stop) {
        std::unique_lock lock(mu_);
        const bool ok = cv_.wait(lock, stop, [this] { return used_ < kMaxConcurrentProcesses; });
        if (ok) ++used_;
        return ok;
    }
    void release() {
        {
            std::lock_guard lock(mu_);
            --used_;
        }
        cv_.notify_one();
    }

private:
    std::mutex mu_;
    std::condition_variable_any cv_;
    std::size_t used_{0};
};

Permits& permits() {
    static Permits instance;
    return instance;
}

class PermitGuard {
public:
    PermitGuard() = default;
    ~PermitGuard() {
        if (held_) permits().release();
    }
    PermitGuard(const PermitGuard&) = delete;
    PermitGuard& operator=(const PermitGuard&) = delete;
    bool acquire(const std::stop_token& stop) {
        held_ = permits().acquire(stop);
        return held_;
    }

private:
    bool held_{false};
};

enum class Mode : std::uint8_t { FirstLine, Drain };

struct Exchange {
    bool cancelled{false};
    std::string out;  // FirstLine: bytes read so far
};

// The manifest may have changed since it was approved and loaded: re-check the bytes.
Result<void> recheck(const CheckedModule& module) {
    auto bytes = read_manifest(module.dir);
    if (!bytes) return Result<void>::err(bytes.error());
    if (sha256_hex(bytes.value()) != module.sha256) {
        return Result<void>::err(std::string(kChangedProblem));
    }
    return Result<void>::ok();
}

std::string timed_out(std::chrono::milliseconds t) {
    return "timed out after " + std::to_string(t.count()) + " ms";
}

#ifdef _WIN32

std::wstring widen(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(std::max(n, 0)), L'\0');
    if (n > 0) {
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    }
    return out;
}

std::string win_error(DWORD code) {
    wchar_t* buf = nullptr;
    const DWORD n = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    std::string msg;
    if (n > 0 && buf) {
        const int len = WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(n), nullptr, 0, nullptr, nullptr);
        msg.resize(static_cast<std::size_t>(std::max(len, 0)));
        if (len > 0) WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(n), msg.data(), len, nullptr, nullptr);
    }
    if (buf) LocalFree(buf);
    while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r' || msg.back() == ' ' || msg.back() == '.')) {
        msg.pop_back();
    }
    return msg.empty() ? ("error " + std::to_string(code)) : msg;
}

// Quote one argument so CommandLineToArgvW / the MSVC CRT read it back unchanged.
void append_quoted(std::wstring& cmd, const std::wstring& arg) {
    if (!cmd.empty()) cmd.push_back(L' ');
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        cmd += arg;
        return;
    }
    cmd.push_back(L'"');
    for (auto it = arg.begin();; ++it) {
        std::size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it;
            ++backslashes;
        }
        if (it == arg.end()) {
            cmd.append(backslashes * 2, L'\\');
            break;
        }
        if (*it == L'"') {
            cmd.append(backslashes * 2 + 1, L'\\');
        } else {
            cmd.append(backslashes, L'\\');
        }
        cmd.push_back(*it);
    }
    cmd.push_back(L'"');
}

class Handle {
public:
    Handle() = default;
    explicit Handle(HANDLE h) noexcept : h_(h == INVALID_HANDLE_VALUE ? nullptr : h) {}
    ~Handle() { reset(); }
    Handle(Handle&& o) noexcept : h_(std::exchange(o.h_, nullptr)) {}
    Handle& operator=(Handle&& o) noexcept {
        if (this != &o) {
            reset();
            h_ = std::exchange(o.h_, nullptr);
        }
        return *this;
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    void reset() noexcept {
        if (h_) CloseHandle(h_);
        h_ = nullptr;
    }
    [[nodiscard]] HANDLE get() const noexcept { return h_; }
    explicit operator bool() const noexcept { return h_ != nullptr; }

private:
    HANDLE h_{nullptr};
};

// An overlapped named pipe: `server` stays here, `client` is inherited by the child.
bool make_pipe(bool child_writes, Handle& server, Handle& client) {
    static std::atomic<std::uint64_t> counter{0};
    const std::wstring name = L"\\\\.\\pipe\\dlcore-module-" + std::to_wstring(GetCurrentProcessId()) +
                              L"-" + std::to_wstring(counter.fetch_add(1)) + L"-" +
                              std::to_wstring(GetTickCount64());
    const DWORD access = (child_writes ? PIPE_ACCESS_INBOUND : PIPE_ACCESS_OUTBOUND) |
                         FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE;
    server = Handle(CreateNamedPipeW(name.c_str(), access,
                                     PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                     1, 64 * 1024, 64 * 1024, 0, nullptr));
    if (!server) return false;
    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    client = Handle(CreateFileW(name.c_str(), child_writes ? GENERIC_WRITE : GENERIC_READ, 0, &sa,
                                OPEN_EXISTING, 0, nullptr));
    return static_cast<bool>(client);
}

std::vector<wchar_t> environment_block() {
    std::vector<wchar_t> block;
    for (const char* key : kEnvKeep) {
        const std::wstring wkey = widen(key);
        const DWORD n = GetEnvironmentVariableW(wkey.c_str(), nullptr, 0);
        if (n == 0) continue;
        std::wstring value(n, L'\0');
        const DWORD got = GetEnvironmentVariableW(wkey.c_str(), value.data(), n);
        if (got == 0 || got >= n) continue;
        value.resize(got);
        const std::wstring entry = wkey + L"=" + value;
        block.insert(block.end(), entry.begin(), entry.end());
        block.push_back(L'\0');
    }
    if (block.empty()) block.push_back(L'\0');
    block.push_back(L'\0');
    return block;
}

class Overlapped {
public:
    Overlapped() { ov_.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
    ~Overlapped() {
        if (ov_.hEvent) CloseHandle(ov_.hEvent);
    }
    Overlapped(const Overlapped&) = delete;
    Overlapped& operator=(const Overlapped&) = delete;
    OVERLAPPED* get() noexcept { return &ov_; }
    HANDLE event() const noexcept { return ov_.hEvent; }
    bool pending{false};

private:
    OVERLAPPED ov_{};
};

Result<Exchange> run(const CheckedModule& module, std::string_view request, Mode mode,
                     const std::stop_token& stop) {
    Handle in_srv, in_cli, out_srv, out_cli;
    if (!make_pipe(false, in_srv, in_cli) || !make_pipe(true, out_srv, out_cli)) {
        return Result<Exchange>::err("cannot start: " + win_error(GetLastError()));
    }
    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    Handle nul(CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                           OPEN_EXISTING, 0, nullptr));
    if (!nul) return Result<Exchange>::err("cannot start: " + win_error(GetLastError()));

    // Only these three handles are inherited, whatever other threads are doing.
    std::array<HANDLE, 3> inherit{in_cli.get(), out_cli.get(), nul.get()};
    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::vector<unsigned char> attr_buf(attr_size);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());
    if (!InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size)) {
        return Result<Exchange>::err("cannot start: " + win_error(GetLastError()));
    }
    struct AttrGuard {
        LPPROC_THREAD_ATTRIBUTE_LIST a;
        ~AttrGuard() { DeleteProcThreadAttributeList(a); }
    } attr_guard{attrs};
    if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit.data(),
                                   sizeof(HANDLE) * inherit.size(), nullptr, nullptr)) {
        return Result<Exchange>::err("cannot start: " + win_error(GetLastError()));
    }

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = in_cli.get();
    si.StartupInfo.hStdOutput = out_cli.get();
    si.StartupInfo.hStdError = nul.get();
    si.lpAttributeList = attrs;

    const std::wstring program = module.program.wstring();
    std::wstring cmdline;
    append_quoted(cmdline, program);
    for (std::size_t i = 1; i < module.manifest.command.size(); ++i) {
        append_quoted(cmdline, widen(module.manifest.command[i]));
    }
    auto env = environment_block();
    const std::wstring cwd = module.dir.wstring();

    // A job kills the module and anything it started.
    Handle job(CreateJobObjectW(nullptr, nullptr));
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &info, sizeof(info));
    }

    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(program.c_str(), cmdline.data(), nullptr, nullptr, TRUE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT |
                            CREATE_SUSPENDED,
                        env.data(), cwd.c_str(), &si.StartupInfo, &pi)) {
        return Result<Exchange>::err("cannot start: " + win_error(GetLastError()));
    }
    Handle process(pi.hProcess);
    Handle thread(pi.hThread);
    const bool in_job = job && AssignProcessToJobObject(job.get(), process.get());
    ResumeThread(thread.get());
    thread.reset();
    in_cli.reset();
    out_cli.reset();
    nul.reset();

    const auto timeout = module.timeout();
    const auto deadline = Clock::now() + timeout;
    Exchange ex;
    std::string line(request);
    line.push_back('\n');
    std::array<char, 8192> chunk{};
    Overlapped wov, rov;
    bool eof = false;
    bool exited = false;
    std::optional<std::string> failure;

    // Start the write; a module that never reads stdin must not stall us.
    if (WriteFile(in_srv.get(), line.data(), static_cast<DWORD>(line.size()), nullptr, wov.get())) {
        in_srv.reset();
    } else if (GetLastError() == ERROR_IO_PENDING) {
        wov.pending = true;
    } else {
        in_srv.reset();
    }
    auto line_done = [&]() {
        return mode == Mode::FirstLine &&
               (ex.out.find('\n') != std::string::npos || ex.out.size() > kMaxStdout);
    };
    // Issue reads until one is pending, the stream ends or the line is complete.
    auto start_read = [&]() {
        while (!eof && !line_done()) {
            if (ReadFile(out_srv.get(), chunk.data(), static_cast<DWORD>(chunk.size()), nullptr, rov.get())) {
                DWORD n = 0;
                GetOverlappedResult(out_srv.get(), rov.get(), &n, FALSE);
                if (mode == Mode::FirstLine) ex.out.append(chunk.data(), n);
                continue;
            }
            if (GetLastError() == ERROR_IO_PENDING) {
                rov.pending = true;
                return;
            }
            eof = true;  // ERROR_BROKEN_PIPE or any other failure ends the stream
        }
    };
    start_read();

    while (true) {
        if (line_done()) break;
        if (mode == Mode::FirstLine && eof) break;
        if (mode == Mode::Drain && eof && exited) break;
        if (stop.stop_requested()) {
            ex.cancelled = true;
            break;
        }
        const auto now = Clock::now();
        if (now >= deadline) {
            failure = timed_out(timeout);
            break;
        }
        std::vector<HANDLE> waits;
        if (wov.pending) waits.push_back(wov.event());
        if (rov.pending) waits.push_back(rov.event());
        if (mode == Mode::Drain && !exited) waits.push_back(process.get());
        const auto slice = std::min<Clock::duration>(kPollSlice, deadline - now);
        const auto ms = static_cast<DWORD>(
            std::max<long long>(1, std::chrono::duration_cast<std::chrono::milliseconds>(slice).count()));
        if (waits.empty()) {
            Sleep(ms);
            continue;
        }
        WaitForMultipleObjects(static_cast<DWORD>(waits.size()), waits.data(), FALSE, ms);
        if (wov.pending && WaitForSingleObject(wov.event(), 0) == WAIT_OBJECT_0) {
            DWORD n = 0;
            GetOverlappedResult(in_srv.get(), wov.get(), &n, FALSE);
            wov.pending = false;
            in_srv.reset();
        }
        if (rov.pending && WaitForSingleObject(rov.event(), 0) == WAIT_OBJECT_0) {
            DWORD n = 0;
            const BOOL ok = GetOverlappedResult(out_srv.get(), rov.get(), &n, FALSE);
            rov.pending = false;
            if (!ok) {
                eof = true;
            } else {
                if (mode == Mode::FirstLine) ex.out.append(chunk.data(), n);
                start_read();
            }
        }
        if (mode == Mode::Drain && !exited && WaitForSingleObject(process.get(), 0) == WAIT_OBJECT_0) {
            exited = true;
        }
    }

    // Cancel outstanding I/O before the buffers go away.
    DWORD ignored = 0;
    if (wov.pending) {
        CancelIoEx(in_srv.get(), wov.get());
        GetOverlappedResult(in_srv.get(), wov.get(), &ignored, TRUE);
    }
    if (rov.pending) {
        CancelIoEx(out_srv.get(), rov.get());
        GetOverlappedResult(out_srv.get(), rov.get(), &ignored, TRUE);
    }
    in_srv.reset();
    out_srv.reset();
    if (in_job) TerminateJobObject(job.get(), 1);
    TerminateProcess(process.get(), 1);
    WaitForSingleObject(process.get(), static_cast<DWORD>(kKillGrace.count()));
    if (failure) return Result<Exchange>::err(*failure);
    return Result<Exchange>::ok(std::move(ex));
}

#else  // POSIX

class Fd {
public:
    Fd() = default;
    explicit Fd(int fd) noexcept : fd_(fd) {}
    ~Fd() { reset(); }
    Fd(Fd&& o) noexcept : fd_(std::exchange(o.fd_, -1)) {}
    Fd& operator=(Fd&& o) noexcept {
        if (this != &o) {
            reset();
            fd_ = std::exchange(o.fd_, -1);
        }
        return *this;
    }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    void reset() noexcept {
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
    }
    [[nodiscard]] int get() const noexcept { return fd_; }
    explicit operator bool() const noexcept { return fd_ >= 0; }

private:
    int fd_{-1};
};

void set_cloexec(int fd) { ::fcntl(fd, F_SETFD, ::fcntl(fd, F_GETFD) | FD_CLOEXEC); }
void set_nonblock(int fd) { ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK); }

bool make_pipe(Fd& read_end, Fd& write_end) {
    int fds[2]{-1, -1};
#ifdef __linux__
    if (::pipe2(fds, O_CLOEXEC) != 0) return false;  // no window for a concurrent fork
#else
    if (::pipe(fds) != 0) return false;
#endif
    read_end = Fd(fds[0]);
    write_end = Fd(fds[1]);
    set_cloexec(fds[0]);
    set_cloexec(fds[1]);
    return true;
}

std::string errno_text(int err) { return std::strerror(err); }

Result<Exchange> run(const CheckedModule& module, std::string_view request, Mode mode,
                     const std::stop_token& stop) {
    // stdin is a socket so a write to a module that exited never raises SIGPIPE.
    int sv[2]{-1, -1};
#ifdef SOCK_CLOEXEC
    constexpr int kSockType = SOCK_STREAM | SOCK_CLOEXEC;
#else
    constexpr int kSockType = SOCK_STREAM;
#endif
    if (::socketpair(AF_UNIX, kSockType, 0, sv) != 0) {
        return Result<Exchange>::err("cannot start: " + errno_text(errno));
    }
    Fd in_parent(sv[0]);
    Fd in_child(sv[1]);
    set_cloexec(sv[0]);
    set_cloexec(sv[1]);
#ifdef SO_NOSIGPIPE
    const int one = 1;
    ::setsockopt(sv[0], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    Fd out_read, out_write, err_read, err_write;
    if (!make_pipe(out_read, out_write) || !make_pipe(err_read, err_write)) {
        return Result<Exchange>::err("cannot start: " + errno_text(errno));
    }

    // Everything the child needs is built before fork (only async-signal-safe calls after).
    const std::string program = module.program.string();
    const std::string cwd = module.dir.string();
    std::vector<std::string> args;
    args.push_back(program);
    for (std::size_t i = 1; i < module.manifest.command.size(); ++i) args.push_back(module.manifest.command[i]);
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    std::vector<std::string> env_strings;
    for (const char* key : kEnvKeep) {
        if (const char* v = std::getenv(key)) env_strings.push_back(std::string(key) + "=" + v);
    }
    std::vector<char*> envp;
    for (auto& e : env_strings) envp.push_back(e.data());
    envp.push_back(nullptr);

    const pid_t pid = ::fork();
    if (pid < 0) return Result<Exchange>::err("cannot start: " + errno_text(errno));
    if (pid == 0) {
        ::setpgid(0, 0);
        struct sigaction dfl {};
        dfl.sa_handler = SIG_DFL;
        ::sigaction(SIGPIPE, &dfl, nullptr);
        ::sigaction(SIGINT, &dfl, nullptr);
        sigset_t none;
        ::sigemptyset(&none);
        ::sigprocmask(SIG_SETMASK, &none, nullptr);
        const int devnull = ::open("/dev/null", O_WRONLY);
        int err = 0;
        if (::dup2(in_child.get(), 0) < 0 || ::dup2(out_write.get(), 1) < 0 ||
            (devnull >= 0 && ::dup2(devnull, 2) < 0)) {
            err = errno;
        } else if (::chdir(cwd.c_str()) != 0) {
            err = errno;
        } else {
            ::execve(program.c_str(), argv.data(), envp.data());
            err = errno;
        }
        [[maybe_unused]] const auto w = ::write(err_write.get(), &err, sizeof(err));
        ::_exit(127);
    }
    in_child.reset();
    out_write.reset();
    err_write.reset();

    bool reaped = false;
    auto kill_and_reap = [&]() {
        if (reaped) return;
        ::kill(-pid, SIGKILL);
        ::kill(pid, SIGKILL);
        int status = 0;
        const auto until = Clock::now() + kKillGrace;
        while (::waitpid(pid, &status, WNOHANG) == 0 && Clock::now() < until) {
            ::poll(nullptr, 0, 10);
        }
        reaped = true;
    };

    // exec succeeded when the CLOEXEC error pipe closes without data.
    int child_err = 0;
    ssize_t got = 0;
    do {
        got = ::read(err_read.get(), &child_err, sizeof(child_err));
    } while (got < 0 && errno == EINTR);
    if (got == static_cast<ssize_t>(sizeof(child_err))) {
        kill_and_reap();
        return Result<Exchange>::err("cannot start: " + errno_text(child_err));
    }
    err_read.reset();

    set_nonblock(in_parent.get());
    set_nonblock(out_read.get());
    const auto timeout = module.timeout();
    const auto deadline = Clock::now() + timeout;
    Exchange ex;
    std::string line(request);
    line.push_back('\n');
    std::size_t written = 0;
    bool eof = false;
    bool exited = false;
    std::optional<std::string> failure;
    std::array<char, 8192> chunk{};
    auto line_done = [&]() {
        return mode == Mode::FirstLine &&
               (ex.out.find('\n') != std::string::npos || ex.out.size() > kMaxStdout);
    };

    while (true) {
        if (line_done()) break;
        if (mode == Mode::FirstLine && eof) break;
        if (mode == Mode::Drain && eof) {
            int status = 0;
            if (!exited && ::waitpid(pid, &status, WNOHANG) == pid) {
                exited = true;
                reaped = true;
            }
            if (exited) break;
        }
        if (stop.stop_requested()) {
            ex.cancelled = true;
            break;
        }
        const auto now = Clock::now();
        if (now >= deadline) {
            failure = timed_out(timeout);
            break;
        }
        std::array<pollfd, 2> fds{};
        nfds_t n = 0;
        if (in_parent) fds[n++] = pollfd{in_parent.get(), POLLOUT, 0};
        if (!eof) fds[n++] = pollfd{out_read.get(), POLLIN, 0};
        const auto slice = std::min<Clock::duration>(kPollSlice, deadline - now);
        const int ms = static_cast<int>(
            std::max<long long>(1, std::chrono::duration_cast<std::chrono::milliseconds>(slice).count()));
        if (::poll(fds.data(), n, ms) < 0 && errno != EINTR) {
            failure = "cannot read response: " + errno_text(errno);
            break;
        }
        if (in_parent) {
            const ssize_t w = ::send(in_parent.get(), line.data() + written, line.size() - written, MSG_NOSIGNAL);
            if (w > 0) written += static_cast<std::size_t>(w);
            if ((w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) || written >= line.size()) {
                in_parent.reset();  // done, or the module stopped reading: ignore
            }
        }
        while (!eof && !line_done()) {
            const ssize_t r = ::read(out_read.get(), chunk.data(), chunk.size());
            if (r > 0) {
                if (mode == Mode::FirstLine) ex.out.append(chunk.data(), static_cast<std::size_t>(r));
                continue;
            }
            if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
            eof = true;
        }
    }
    in_parent.reset();
    out_read.reset();
    kill_and_reap();
    if (failure) return Result<Exchange>::err(*failure);
    return Result<Exchange>::ok(std::move(ex));
}

#endif

}  // namespace

Result<std::optional<std::string>> call_module(
    const CheckedModule& module, std::string_view request, std::stop_token stop) {
    using R = Result<std::optional<std::string>>;
    PermitGuard permit;
    if (!permit.acquire(stop)) return R::ok(std::nullopt);
    if (auto ok = recheck(module); !ok) return R::err(ok.error());
    auto ran = run(module, request, Mode::FirstLine, stop);
    if (!ran) return R::err(ran.error());
    Exchange ex = std::move(ran).value();
    if (ex.cancelled) return R::ok(std::nullopt);
    std::string& buf = ex.out;
    if (const auto nl = buf.find('\n'); nl != std::string::npos) buf.resize(nl);
    if (buf.size() > kMaxStdout) return R::err("response is larger than 64 KiB");
    if (!buf.empty() && buf.back() == '\r') buf.pop_back();
    return R::ok(std::move(buf));
}

Result<void> deliver_event(const CheckedModule& module, std::string_view request, std::stop_token stop) {
    PermitGuard permit;
    if (!permit.acquire(stop)) return Result<void>::err("cancelled");
    if (auto ok = recheck(module); !ok) return ok;
    auto ran = run(module, request, Mode::Drain, stop);
    if (!ran) return Result<void>::err(ran.error());
    if (ran.value().cancelled) return Result<void>::err("cancelled");
    return Result<void>::ok();
}

}  // namespace dlcore::modules
