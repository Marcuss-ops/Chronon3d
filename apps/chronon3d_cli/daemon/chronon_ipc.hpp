#pragma once

// ═══════════════════════════════════════════════════════════════════════════
// chronon_ipc.hpp — Unix-domain socket IPC for the persistent Chronon3d
// render daemon (RenderingGen → Chronon).
//
// The daemon keeps a warm RenderEngine (framebuffer pools, font engines,
// glyph atlases, image caches, node caches, and — on GPU hosts — the device,
// pipeline cache and VRAM cache) alive across hundreds of jobs.  A client
// (RenderingGen) speaks a small length-prefixed binary protocol over a
// UNIX-domain stream socket:
//
//   Request frame = MAGIC(u32) | COMMAND(u32) | PAYLOAD_LEN(u32) | PAYLOAD
//   Reply   frame = MAGIC(u32) | STATUS(u32)  | MESSAGE_LEN(u32) | MESSAGE
//
// All multi-byte integers are big-endian (network byte order) so the wire
// format is independent of host endianness.
//
// Command payloads:
//   PREFETCH_ASSET  <asset-path>              warm the asset cache
//   PREPARE_PLAN    <composition-id>          compile + plan once
//   RENDER_OVERLAY  "<frame> [output-path]"   render + save a frame
//   RENDER_JOB      <json>                    render a chronon.render-plan.v2
//                                            file: {"job_id" (optional),
//                                            "plan_path", "assets_root",
//                                            "output", "backend", "report",
//                                            "range_enabled", "first_frame",
//                                            "last_frame", "audio_source_path",
//                                            "encode_preset", "receipt_verify",
//                                            "execution_requirements",
//                                            "output_spec"}; replies JSON
//                                            {"status":"ok","output":"..."}
//   RENDER_BATCH    <json>                    render an ordered array of
//                                            RENDER_JOB payload objects while
//                                            retaining this daemon's device,
//                                            renderer and asset runtimes;
//                                            replies with per-job outcomes
//   GET_JOB_STATUS <job-id>                 inspect one RENDER_JOB lifecycle
//
// RENDER_JOB range parity: first/last are honored ONLY when range_enabled is
// true, and an explicit first=0/last=0 pair is a single-frame chunk at frame
// 0 — never an absent range (whole-plan render).
//   CACHE_STATS     (empty)                   cache diagnostics of the live runtime
//   STATUS          (empty)                   engine statistics
//   SHUTDOWN        (empty)                   stop serving
//
// This header is deliberately self-contained (C++ standard library + POSIX
// sockets only — no spdlog, no Vulkan, no Chronon3d headers) so both the
// in-repo daemon and an out-of-repo RenderingGen client can share the same
// wire contract without pulling in the full dependency graph.
// ═══════════════════════════════════════════════════════════════════════════

#include <cerrno>
#include <atomic>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <mutex>
#include <vector>

#ifndef _WIN32
#include <sys/socket.h>
#include <sys/un.h>
#include <poll.h>
#include <unistd.h>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#ifndef MSG_NOSIGNAL
// Non-Linux platforms that lack MSG_NOSIGNAL fall back to plain send();
// SIGPIPE suppression there is the caller's responsibility.
#define MSG_NOSIGNAL 0
#endif

namespace chronon3d::cli::ipc {

// ── Wire constants ─────────────────────────────────────────────────────────

inline constexpr std::uint32_t kProtocolMagic  = 0x43484e33u;  // "CHN3"
inline constexpr std::uint32_t kProtocolVersion = 1u;
inline constexpr std::size_t   kHeaderBytes     = 12u;         // 3 × u32
inline constexpr std::size_t   kMaxPayloadBytes = 64u * 1024u * 1024u;  // 64 MiB

enum class Command : std::uint32_t {
    PrefetchAsset = 1,   ///< payload: asset path → warm asset cache
    PreparePlan   = 2,   ///< payload: composition id → compile + plan once
    RenderOverlay = 3,   ///< payload: "<frame> [output]" → render + save
    Status        = 4,   ///< no payload → engine statistics
    Shutdown      = 5,   ///< no payload → stop serving
    RenderJob     = 6,   ///< payload: JSON render-plan request (full parity fields)
    AssembleSegments = 7, ///< payload: JSON {input_paths, output_path, fragmented_mp4, audio_source_path, audio_target_sample_rate}
    GetJobStatus  = 8,   ///< payload: daemon job_id → JSON lifecycle snapshot
    RenderBatch   = 9,   ///< payload: JSON {jobs:[RENDER_JOB payload, ...]}
    CacheStats    = 10,  ///< no payload → live RuntimeContext cache snapshot
    Capabilities  = 11,  ///< no payload → canonical doctor declaration of the RUNNING daemon + runtime envelope
};

enum class Status : std::uint32_t {
    Ok         = 0,
    Error      = 1,
    NotFound   = 2,
    BadRequest = 3,
    Shutdown   = 4,      ///< acknowledged shutdown
};

// ── Framing codec (pure functions — shared by daemon + client) ─────────────

struct Request {
    Command     cmd{Command::Status};
    std::string payload;
};

struct Reply {
    Status      status{Status::Ok};
    std::string message;
};

namespace detail {

inline std::uint32_t read_be32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8)  |
            static_cast<std::uint32_t>(p[3]);
}

inline void write_be32(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>((v >> 24) & 0xffu);
    p[1] = static_cast<std::uint8_t>((v >> 16) & 0xffu);
    p[2] = static_cast<std::uint8_t>((v >> 8)  & 0xffu);
    p[3] = static_cast<std::uint8_t>( v        & 0xffu);
}

#ifdef _WIN32
using PipeHandle = HANDLE;

inline bool read_exact(PipeHandle pipe, std::uint8_t* buffer, std::size_t size) noexcept {
    std::size_t done = 0;
    while (done < size) {
        const DWORD request = static_cast<DWORD>(std::min<std::size_t>(size - done, MAXDWORD));
        DWORD received = 0;
        if (!::ReadFile(pipe, buffer + done, request, &received, nullptr) || received == 0)
            return false;
        done += received;
    }
    return true;
}

inline bool write_exact(PipeHandle pipe, const std::uint8_t* buffer, std::size_t size) noexcept {
    std::size_t done = 0;
    while (done < size) {
        const DWORD request = static_cast<DWORD>(std::min<std::size_t>(size - done, MAXDWORD));
        DWORD written = 0;
        if (!::WriteFile(pipe, buffer + done, request, &written, nullptr) || written == 0)
            return false;
        done += written;
    }
    return true;
}

inline std::wstring pipe_name(std::string_view path) {
    std::uint64_t hash = 14695981039346656037ull;
    for (const unsigned char byte : path) {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    wchar_t suffix[17]{};
    swprintf_s(suffix, L"%016llx", static_cast<unsigned long long>(hash));
    return std::wstring(L"\\\\.\\pipe\\chronon3d_") + suffix;
}

inline HANDLE create_pipe_instance(std::string_view path) noexcept {
    const std::wstring name = pipe_name(path);
    return ::CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX,
                              PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                              PIPE_UNLIMITED_INSTANCES,
                              64u * 1024u, 64u * 1024u, 0, nullptr);
}
#else
/// Read exactly `n` bytes from a stream socket. Handles EINTR and partial reads.
inline bool read_exact(int fd, std::uint8_t* buf, std::size_t n) noexcept {
    std::size_t done = 0;
    while (done < n) {
        const ssize_t r = ::recv(fd, buf + done, n - done, 0);
        if (r > 0) { done += static_cast<std::size_t>(r); continue; }
        if (r == 0) return false;
        if (errno == EINTR) continue;
        return false;
    }
    return true;
}
/// Write exactly `n` bytes to a stream socket. Handles EINTR and partial writes.
inline bool write_exact(int fd, const std::uint8_t* buf, std::size_t n) noexcept {
    std::size_t done = 0;
    while (done < n) {
        const ssize_t w = ::send(fd, buf + done, n - done, MSG_NOSIGNAL);
        if (w > 0) { done += static_cast<std::size_t>(w); continue; }
        if (errno == EINTR) continue;
        return false;
    }
    return true;
}
#endif

} // namespace detail

/// Serialize a request into a wire frame (magic + command + payload-len + payload).
inline std::vector<std::uint8_t> encode_request(Command cmd,
                                                std::string_view payload = {}) {
    std::vector<std::uint8_t> out(kHeaderBytes + payload.size());
    detail::write_be32(out.data() + 0, kProtocolMagic);
    detail::write_be32(out.data() + 4, static_cast<std::uint32_t>(cmd));
    detail::write_be32(out.data() + 8, static_cast<std::uint32_t>(payload.size()));
    if (!payload.empty()) {
        std::memcpy(out.data() + kHeaderBytes, payload.data(), payload.size());
    }
    return out;
}

/// Parse + validate a request frame.  Returns nullopt on malformed input.
inline std::optional<Request> decode_request(const std::uint8_t* data,
                                             std::size_t len) noexcept {
    if (data == nullptr || len < kHeaderBytes) return std::nullopt;
    if (detail::read_be32(data) != kProtocolMagic) return std::nullopt;
    const std::uint32_t cmd  = detail::read_be32(data + 4);
    const std::uint32_t plen = detail::read_be32(data + 8);
    if (plen > kMaxPayloadBytes || len != kHeaderBytes + plen) return std::nullopt;
    Request req;
    req.cmd = static_cast<Command>(cmd);
    req.payload.assign(reinterpret_cast<const char*>(data + kHeaderBytes), plen);
    return req;
}

/// Serialize a reply into a wire frame (magic + status + message-len + message).
inline std::vector<std::uint8_t> encode_reply(Status status,
                                              std::string_view message = {}) {
    std::vector<std::uint8_t> out(kHeaderBytes + message.size());
    detail::write_be32(out.data() + 0, kProtocolMagic);
    detail::write_be32(out.data() + 4, static_cast<std::uint32_t>(status));
    detail::write_be32(out.data() + 8, static_cast<std::uint32_t>(message.size()));
    if (!message.empty()) {
        std::memcpy(out.data() + kHeaderBytes, message.data(), message.size());
    }
    return out;
}

/// Parse + validate a reply frame.  Returns nullopt on malformed input.
inline std::optional<Reply> decode_reply(const std::uint8_t* data,
                                         std::size_t len) noexcept {
    if (data == nullptr || len < kHeaderBytes) return std::nullopt;
    if (detail::read_be32(data) != kProtocolMagic) return std::nullopt;
    const std::uint32_t status = detail::read_be32(data + 4);
    const std::uint32_t mlen   = detail::read_be32(data + 8);
    if (mlen > kMaxPayloadBytes || len != kHeaderBytes + mlen) return std::nullopt;
    Reply rep;
    rep.status = static_cast<Status>(status);
    rep.message.assign(reinterpret_cast<const char*>(data + kHeaderBytes), mlen);
    return rep;
}

// ── Socket transport ───────────────────────────────────────────────────────

using RequestHandler = std::function<Reply(const Request&)>;

namespace detail {

inline Reply dispatch_request_safely(const RequestHandler& handler,
                                     const Request& request) {
    try {
        return handler(request);
    } catch (const std::exception& exception) {
        return Reply{Status::Error,
                     std::string{"IPC request failed: "} + exception.what()};
    } catch (...) {
        return Reply{Status::Error,
                     "IPC request failed with a non-standard exception"};
    }
}

} // namespace detail

#ifdef _WIN32
// Windows uses a named pipe behind the same public path-based transport API.
// The filesystem path is hashed into a local pipe name so daemon and client
// callers keep the existing cross-platform command line and protocol.
class UnixSocketServer {
public:
    UnixSocketServer() = default;
    ~UnixSocketServer() { close(); }
    UnixSocketServer(const UnixSocketServer&) = delete;
    UnixSocketServer& operator=(const UnixSocketServer&) = delete;
    void listen(std::string_view path) {
        close();
        m_path = std::string(path);
        if (m_path.empty()) {
            throw std::system_error(std::make_error_code(std::errc::invalid_argument),
                                    "ipc pipe path is empty");
        }
        m_pipe = detail::create_pipe_instance(m_path);
        if (m_pipe == INVALID_HANDLE_VALUE) {
            const DWORD error = ::GetLastError();
            m_path.clear();
            throw std::system_error(static_cast<int>(error), std::system_category(),
                                    "ipc::CreateNamedPipe");
        }
        std::error_code removeError;
        std::filesystem::remove(m_path, removeError);
        std::ofstream endpoint(m_path, std::ios::binary | std::ios::out);
        if (!endpoint) {
            close();
            throw std::system_error(std::make_error_code(std::errc::io_error),
                                    "ipc::publish endpoint marker");
        }
    }
    int serve(const RequestHandler& handler) noexcept {
        for (;;) {
            HANDLE pipe = m_pipe;
            if (pipe == INVALID_HANDLE_VALUE) return ERROR_INVALID_HANDLE;
            const BOOL connected = ::ConnectNamedPipe(pipe, nullptr);
            const DWORD connectError = connected ? ERROR_SUCCESS : ::GetLastError();
            if (!connected && connectError != ERROR_PIPE_CONNECTED) {
                if (connectError == ERROR_OPERATION_ABORTED || connectError == ERROR_INVALID_HANDLE)
                    return 0;
                return static_cast<int>(connectError);
            }

            bool shutdown = false;
            while (serve_once(pipe, handler, &shutdown)) {}
            ::FlushFileBuffers(pipe);
            ::DisconnectNamedPipe(pipe);
            ::CloseHandle(pipe);
            m_pipe = INVALID_HANDLE_VALUE;
            if (shutdown) return 0;

            pipe = detail::create_pipe_instance(m_path);
            if (pipe == INVALID_HANDLE_VALUE) return static_cast<int>(::GetLastError());
            m_pipe = pipe;
        }
    }
    int serve_concurrent(const RequestHandler& handler) noexcept {
        if (m_path.empty()) return ERROR_INVALID_HANDLE;
        struct SharedState {
            std::atomic<bool> stopping{false};
            std::mutex mutex;
            std::vector<HANDLE> pipes;
        };
        const auto state = std::make_shared<SharedState>();
        constexpr std::size_t kAcceptors = 8;
        std::vector<std::thread> workers;
        try {
            workers.reserve(kAcceptors);
            for (std::size_t index = 0; index < kAcceptors; ++index) {
                workers.emplace_back([this, &handler, state, index] {
                    HANDLE pipe = INVALID_HANDLE_VALUE;
                    {
                        std::lock_guard lock(state->mutex);
                        if (index == 0 && m_pipe != INVALID_HANDLE_VALUE) {
                            pipe = m_pipe;
                            m_pipe = INVALID_HANDLE_VALUE;
                        } else {
                            pipe = detail::create_pipe_instance(m_path);
                        }
                        if (pipe == INVALID_HANDLE_VALUE) {
                            state->stopping.store(true, std::memory_order_release);
                            return;
                        }
                        state->pipes.push_back(pipe);
                    }
                    while (!state->stopping.load(std::memory_order_acquire)) {
                        const BOOL connected = ::ConnectNamedPipe(pipe, nullptr);
                        const DWORD connectError = connected ? ERROR_SUCCESS : ::GetLastError();
                        if (!connected && connectError != ERROR_PIPE_CONNECTED) {
                            if (state->stopping.load(std::memory_order_acquire) ||
                                connectError == ERROR_OPERATION_ABORTED ||
                                connectError == ERROR_INVALID_HANDLE) break;
                            state->stopping.store(true, std::memory_order_release);
                            break;
                        }
                        bool shutdown = false;
                        while (serve_once(pipe, handler, &shutdown)) {}
                        ::FlushFileBuffers(pipe);
                        ::DisconnectNamedPipe(pipe);
                        if (shutdown) {
                            state->stopping.store(true, std::memory_order_release);
                            std::lock_guard lock(state->mutex);
                            for (const HANDLE active : state->pipes) {
                                ::CancelIoEx(active, nullptr);
                                ::DisconnectNamedPipe(active);
                            }
                        }
                        if (state->stopping.load(std::memory_order_acquire)) break;
                        ::CloseHandle(pipe);
                        {
                            std::lock_guard lock(state->mutex);
                            state->pipes.erase(std::remove(state->pipes.begin(), state->pipes.end(), pipe),
                                               state->pipes.end());
                            pipe = detail::create_pipe_instance(m_path);
                            if (pipe == INVALID_HANDLE_VALUE) {
                                state->stopping.store(true, std::memory_order_release);
                                break;
                            }
                            state->pipes.push_back(pipe);
                        }
                    }
                    if (pipe != INVALID_HANDLE_VALUE) {
                        ::CancelIoEx(pipe, nullptr);
                        ::DisconnectNamedPipe(pipe);
                        ::CloseHandle(pipe);
                        std::lock_guard lock(state->mutex);
                        state->pipes.erase(std::remove(state->pipes.begin(), state->pipes.end(), pipe),
                                           state->pipes.end());
                    }
                });
            }
        } catch (...) {
            state->stopping.store(true, std::memory_order_release);
            std::lock_guard lock(state->mutex);
            for (const HANDLE active : state->pipes) {
                ::CancelIoEx(active, nullptr);
                ::DisconnectNamedPipe(active);
            }
        }
        for (auto& worker : workers) if (worker.joinable()) worker.join();
        return 0;
    }
    [[nodiscard]] const std::string& path() const noexcept { return m_path; }
    void close() noexcept {
        if (m_pipe != INVALID_HANDLE_VALUE) {
            ::CancelIoEx(m_pipe, nullptr);
            ::DisconnectNamedPipe(m_pipe);
            ::CloseHandle(m_pipe);
            m_pipe = INVALID_HANDLE_VALUE;
        }
        if (!m_path.empty()) {
            std::error_code ignored;
            std::filesystem::remove(m_path, ignored);
        }
        m_path.clear();
    }
private:
    std::string m_path;
    HANDLE m_pipe{INVALID_HANDLE_VALUE};

    static bool serve_once(HANDLE pipe, const RequestHandler& handler, bool* shutdown) noexcept {
        std::uint8_t header[kHeaderBytes];
        if (!detail::read_exact(pipe, header, kHeaderBytes)) return false;
        if (detail::read_be32(header) != kProtocolMagic) {
            const auto bytes = encode_reply(Status::BadRequest, "bad magic");
            detail::write_exact(pipe, bytes.data(), bytes.size());
            return true;
        }
        const std::uint32_t command = detail::read_be32(header + 4);
        const std::uint32_t payloadSize = detail::read_be32(header + 8);
        if (payloadSize > kMaxPayloadBytes) {
            const auto bytes = encode_reply(Status::BadRequest, "payload too large");
            detail::write_exact(pipe, bytes.data(), bytes.size());
            return true;
        }
        std::string payload(payloadSize, '\0');
        if (payloadSize != 0 && !detail::read_exact(
                pipe, reinterpret_cast<std::uint8_t*>(payload.data()), payloadSize)) return false;
        const Request request{static_cast<Command>(command), std::move(payload)};
        const Reply reply = detail::dispatch_request_safely(handler, request);
        const auto bytes = encode_reply(reply.status, reply.message);
        if (!detail::write_exact(pipe, bytes.data(), bytes.size())) return false;
        if (reply.status == Status::Shutdown) {
            *shutdown = true;
            return false;
        }
        return true;
    }
};
class UnixSocketClient {
public:
    UnixSocketClient() = default;
    ~UnixSocketClient() { close(); }
    UnixSocketClient(const UnixSocketClient&) = delete;
    UnixSocketClient& operator=(const UnixSocketClient&) = delete;
    void connect(std::string_view path) {
        close();
        if (path.empty()) {
            throw std::system_error(std::make_error_code(std::errc::invalid_argument),
                                    "ipc pipe path is empty");
        }
        const std::wstring name = detail::pipe_name(path);
        const ULONGLONG deadline = ::GetTickCount64() + 10000;
        for (;;) {
            m_pipe = ::CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (m_pipe != INVALID_HANDLE_VALUE) break;
            const DWORD error = ::GetLastError();
            if (error != ERROR_PIPE_BUSY && error != ERROR_FILE_NOT_FOUND) {
                throw std::system_error(static_cast<int>(error), std::system_category(),
                                        "ipc::CreateFile(pipe)");
            }
            const DWORD remaining = ::GetTickCount64() >= deadline
                ? 0u : static_cast<DWORD>(deadline - ::GetTickCount64());
            if (remaining == 0) {
                throw std::system_error(static_cast<int>(error), std::system_category(),
                                        "ipc::connect timeout");
            }
            ::WaitNamedPipeW(name.c_str(), std::min<DWORD>(remaining, 100));
            ::Sleep(10);
        }
    }
    std::optional<Reply> request(Command cmd, std::string_view payload = {}) noexcept {
        if (m_pipe == INVALID_HANDLE_VALUE || payload.size() > kMaxPayloadBytes) return std::nullopt;
        const auto frame = encode_request(cmd, payload);
        if (!detail::write_exact(m_pipe, frame.data(), frame.size())) return std::nullopt;
        std::uint8_t header[kHeaderBytes];
        if (!detail::read_exact(m_pipe, header, kHeaderBytes) ||
            detail::read_be32(header) != kProtocolMagic) return std::nullopt;
        const std::uint32_t status = detail::read_be32(header + 4);
        const std::uint32_t messageSize = detail::read_be32(header + 8);
        if (messageSize > kMaxPayloadBytes) return std::nullopt;
        std::string message(messageSize, '\0');
        if (messageSize != 0 && !detail::read_exact(
                m_pipe, reinterpret_cast<std::uint8_t*>(message.data()), messageSize))
            return std::nullopt;
        return Reply{static_cast<Status>(status), std::move(message)};
    }
    void close() noexcept {
        if (m_pipe != INVALID_HANDLE_VALUE) {
            ::CloseHandle(m_pipe);
            m_pipe = INVALID_HANDLE_VALUE;
        }
    }
private:
    HANDLE m_pipe{INVALID_HANDLE_VALUE};
};
#else

/// Blocking UNIX-domain socket server.  Binds + listens on a filesystem
/// path, then serves clients one connection at a time until a handler
/// returns `Status::Shutdown` (or a transport error occurs).
class UnixSocketServer {
public:
    UnixSocketServer() = default;
    ~UnixSocketServer() { close(); }
    UnixSocketServer(const UnixSocketServer&) = delete;
    UnixSocketServer& operator=(const UnixSocketServer&) = delete;

    /// Bind + listen on `path`.  Throws std::system_error on failure.
    /// A stale socket file at `path` from a previous run is unlinked first.
    void listen(std::string_view path) {
        close();
        m_path = std::string(path);
        m_fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (m_fd < 0) {
            m_path.clear();
            throw std::system_error(errno, std::generic_category(), "ipc::socket");
        }
        ::unlink(m_path.c_str());  // remove stale socket, if any
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        if (m_path.size() >= sizeof(addr.sun_path)) {
            close();
            throw std::system_error(EOVERFLOW, std::generic_category(),
                                    "ipc::socket path too long");
        }
        std::memcpy(addr.sun_path, m_path.c_str(), m_path.size() + 1);
        if (::bind(m_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            const int e = errno;
            close();
            throw std::system_error(e, std::generic_category(), "ipc::bind");
        }
        if (::listen(m_fd, /*backlog=*/8) != 0) {
            const int e = errno;
            close();
            throw std::system_error(e, std::generic_category(), "ipc::listen");
        }
    }

    /// Blocking accept + serve loop.  Returns 0 on clean shutdown,
    /// or a positive errno value on transport error.
    int serve(const RequestHandler& handler) noexcept {
        for (;;) {
            const int client = ::accept(m_fd, nullptr, nullptr);
            if (client < 0) {
                if (errno == EINTR) continue;
                return errno;
            }
            bool shutdown = false;
            while (serve_once(client, handler, &shutdown)) {}
            ::close(client);
            if (shutdown) return 0;
        }
    }

    /// Concurrent ingress variant. Each client owns its transport thread;
    /// the handler decides its own execution/session serialization. This
    /// keeps socket acceptance independent from a long render request.
    int serve_concurrent(const RequestHandler& handler) noexcept {
        std::atomic<bool> shutdown_requested{false};
        struct ActiveClients {
            std::mutex mutex;
            std::vector<int> fds;
        };
        const auto active = std::make_shared<ActiveClients>();
        std::vector<std::thread> workers;
        while (!shutdown_requested.load(std::memory_order_acquire)) {
            pollfd ready{};
            ready.fd = m_fd;
            ready.events = POLLIN;
            const int polled = ::poll(&ready, 1, 100);
            if (polled < 0) {
                if (errno == EINTR) continue;
                return errno;
            }
            if (polled == 0) continue;
            const int client = ::accept(m_fd, nullptr, nullptr);
            if (client < 0) {
                if (errno == EINTR) continue;
                return errno;
            }
            {
                std::lock_guard lock(active->mutex);
                active->fds.push_back(client);
            }
            workers.emplace_back([client, &handler, &shutdown_requested, active]() {
                bool shutdown = false;
                while (serve_once(client, handler, &shutdown)) {}
                ::close(client);
                {
                    std::lock_guard lock(active->mutex);
                    active->fds.erase(std::remove(active->fds.begin(), active->fds.end(), client),
                                      active->fds.end());
                }
                if (shutdown) {
                    shutdown_requested.store(true, std::memory_order_release);
                    std::lock_guard lock(active->mutex);
                    for (const int fd : active->fds) {
                        if (fd != client) ::shutdown(fd, SHUT_RDWR);
                    }
                }
            });
        }
        for (auto& worker : workers) {
            if (worker.joinable()) worker.join();
        }
        return 0;
    }

    /// Bind path (empty until listen() succeeds).
    [[nodiscard]] const std::string& path() const noexcept { return m_path; }

    /// Close the socket and unlink the socket file.
    void close() noexcept {
        if (m_fd >= 0) {
            ::close(m_fd);
            m_fd = -1;
        }
        if (!m_path.empty()) {
            ::unlink(m_path.c_str());
            m_path.clear();
        }
    }

private:
    /// Read one frame, dispatch it, write the reply.  Returns false on EOF
    /// or transport error; sets *shutdown when the handler returned Shutdown.
    static bool serve_once(int client_fd, const RequestHandler& handler,
                           bool* shutdown) noexcept {
        std::uint8_t header[kHeaderBytes];
        if (!detail::read_exact(client_fd, header, kHeaderBytes)) return false;
        if (detail::read_be32(header) != kProtocolMagic) {
            const auto rep = encode_reply(Status::BadRequest, "bad magic");
            detail::write_exact(client_fd, rep.data(), rep.size());
            return true;
        }
        const std::uint32_t cmd  = detail::read_be32(header + 4);
        const std::uint32_t plen = detail::read_be32(header + 8);
        if (plen > kMaxPayloadBytes) {
            const auto rep = encode_reply(Status::BadRequest, "payload too large");
            detail::write_exact(client_fd, rep.data(), rep.size());
            return true;
        }
        std::string payload(plen, '\0');
        if (plen != 0 &&
            !detail::read_exact(client_fd,
                                reinterpret_cast<std::uint8_t*>(payload.data()),
                                plen)) {
            return false;
        }
        Request req{static_cast<Command>(cmd), std::move(payload)};
        const Reply rep = detail::dispatch_request_safely(handler, req);
        const auto bytes = encode_reply(rep.status, rep.message);
        if (!detail::write_exact(client_fd, bytes.data(), bytes.size())) return false;
        // On shutdown, stop reading further frames from this client so the
        // serve() loop can close the connection and exit immediately.
        if (rep.status == Status::Shutdown) {
            *shutdown = true;
            return false;
        }
        return true;
    }

    int         m_fd{-1};
    std::string m_path;
};

/// Blocking UNIX-domain socket client (RenderingGen side / tests).
class UnixSocketClient {
public:
    UnixSocketClient() = default;
    ~UnixSocketClient() { close(); }
    UnixSocketClient(const UnixSocketClient&) = delete;
    UnixSocketClient& operator=(const UnixSocketClient&) = delete;

    /// Connect to a server socket at `path`.  Throws std::system_error on failure.
    void connect(std::string_view path) {
        close();
        m_fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (m_fd < 0) {
            throw std::system_error(errno, std::generic_category(), "ipc::socket");
        }
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        if (path.size() >= sizeof(addr.sun_path)) {
            close();
            throw std::system_error(EOVERFLOW, std::generic_category(),
                                    "ipc::socket path too long");
        }
        std::memcpy(addr.sun_path, path.data(), path.size());
        addr.sun_path[path.size()] = '\0';
        if (::connect(m_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            const int e = errno;
            close();
            throw std::system_error(e, std::generic_category(), "ipc::connect");
        }
    }

    /// Send a request and read the matching reply.  Returns nullopt on
    /// transport failure.
    std::optional<Reply> request(Command cmd, std::string_view payload = {}) noexcept {
        const auto frame = encode_request(cmd, payload);
        if (!detail::write_exact(m_fd, frame.data(), frame.size())) return std::nullopt;
        std::uint8_t header[kHeaderBytes];
        if (!detail::read_exact(m_fd, header, kHeaderBytes)) return std::nullopt;
        if (detail::read_be32(header) != kProtocolMagic) return std::nullopt;
        const std::uint32_t status = detail::read_be32(header + 4);
        const std::uint32_t mlen   = detail::read_be32(header + 8);
        if (mlen > kMaxPayloadBytes) return std::nullopt;
        std::string message(mlen, '\0');
        if (mlen != 0 &&
            !detail::read_exact(m_fd,
                                reinterpret_cast<std::uint8_t*>(message.data()),
                                mlen)) {
            return std::nullopt;
        }
        return Reply{static_cast<Status>(status), std::move(message)};
    }

    void close() noexcept {
        if (m_fd >= 0) {
            ::close(m_fd);
            m_fd = -1;
        }
    }

private:
    int m_fd{-1};
};

#endif // _WIN32

} // namespace chronon3d::cli::ipc

