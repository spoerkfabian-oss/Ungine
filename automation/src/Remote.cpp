// Sockets (Winsock / POSIX), the files that announce running editors, server and client.
#include "Automation/Remote.h"

#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/Platform.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <format>
#include <system_error>
#include <utility>

namespace Engine::Automation {

namespace fs = std::filesystem;
using Clock  = std::chrono::steady_clock;

namespace {

constexpr std::size_t kMaxMessage = std::size_t{16} << 20;
constexpr std::size_t kMaxClients = 8;
constexpr auto        kRequestTime = std::chrono::seconds(10); // for a whole request to arrive

#ifdef _WIN32
using Handle = SOCKET;
constexpr Handle kNone = INVALID_SOCKET;
void CloseHandleOf(Handle s) { closesocket(s); }
bool WouldBlock() { return WSAGetLastError() == WSAEWOULDBLOCK; }
bool StartSockets()
{
    static const bool started = [] {
        WSADATA data{};
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return started;
}
void Prepare(Handle s) // non-blocking, not inherited by programs we start
{
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
    SetHandleInformation(reinterpret_cast<HANDLE>(s), HANDLE_FLAG_INHERIT, 0);
}
int WaitFor(Handle s, bool write, int milliseconds)
{
    WSAPOLLFD p{};
    p.fd     = s;
    p.events = write ? POLLWRNORM : POLLRDNORM;
    return WSAPoll(&p, 1, milliseconds);
}
constexpr int kSendFlags = 0;
using Length             = int;
#else
using Handle = int;
constexpr Handle kNone = -1;
void CloseHandleOf(Handle s) { close(s); }
bool WouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
bool StartSockets() { return true; }
void Prepare(Handle s)
{
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    fcntl(s, F_SETFD, FD_CLOEXEC);
}
int WaitFor(Handle s, bool write, int milliseconds)
{
    pollfd p{.fd = s, .events = static_cast<short>(write ? POLLOUT : POLLIN), .revents = 0};
    return poll(&p, 1, milliseconds);
}
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL; // no SIGPIPE when the other side is gone
#else
constexpr int kSendFlags = 0;
#endif
using Length = std::size_t;
#endif

class Socket {
public:
    Socket() = default;
    explicit Socket(Handle handle) : m_Handle(handle) {}
    ~Socket() { Close(); }
    Socket(Socket&& o) noexcept : m_Handle(std::exchange(o.m_Handle, kNone)) {}
    Socket& operator=(Socket&& o) noexcept
    {
        if (this != &o) {
            Close();
            m_Handle = std::exchange(o.m_Handle, kNone);
        }
        return *this;
    }
    void Close()
    {
        if (m_Handle != kNone)
            CloseHandleOf(std::exchange(m_Handle, kNone));
    }
    [[nodiscard]] Handle Get() const { return m_Handle; }
    explicit             operator bool() const { return m_Handle != kNone; }

    // Bytes read into `out`; false when the other side closed or failed.
    bool Read(std::string& out) const
    {
        std::array<char, 16384> buffer{};
        for (;;) {
            const auto n = recv(m_Handle, buffer.data(), static_cast<Length>(buffer.size()), 0);
            if (n > 0)
                out.append(buffer.data(), static_cast<std::size_t>(n));
            else
                return n < 0 && WouldBlock();
            if (out.size() > kMaxMessage)
                return true;
        }
    }
    // Sends the front of `data` and removes it; false when the other side is gone.
    bool Write(std::string& data) const
    {
        while (!data.empty()) {
            const auto n = send(m_Handle, data.data(), static_cast<Length>(std::min<std::size_t>(data.size(), 1u << 20)), kSendFlags);
            if (n < 0)
                return WouldBlock();
            data.erase(0, static_cast<std::size_t>(n));
        }
        return true;
    }

private:
    Handle m_Handle = kNone;
};

sockaddr_in Loopback(std::uint16_t port)
{
    sockaddr_in address{};
    address.sin_family      = AF_INET;
    address.sin_port        = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return address;
}

// Takes as long for a wrong token as for the right one.
bool SameToken(const std::string& a, const std::string& b)
{
    unsigned difference = a.size() == b.size() ? 0u : 1u;
    for (std::size_t i = 0; i < b.size(); ++i)
        difference |= static_cast<unsigned char>(i < a.size() ? a[i] : 0) ^ static_cast<unsigned char>(b[i]);
    return difference == 0 && !b.empty();
}

std::string Line(const Json& j) { return j.dump(-1, ' ', false, Json::error_handler_t::replace) + '\n'; }

} // namespace

fs::path SessionDirectory() { return UserConfigDirectory() / "editors"; }

bool RemoteControlEnabled(const fs::path& file)
{
    const std::optional<std::string> text = Vfs::ReadText(file.empty() ? UserConfigDirectory() / "remote_control.json" : file);
    const Json j = text ? Json::parse(*text, nullptr, false) : Json();
    return j.is_object() && j.contains("enabled") && j["enabled"] == true;
}

bool SetRemoteControlEnabled(bool enabled, const fs::path& file)
{
    return WriteFileAtomic(file.empty() ? UserConfigDirectory() / "remote_control.json" : file, Json{{"enabled", enabled}}.dump(2) + '\n');
}

std::vector<EditorSession> EditorSessions(const fs::path& directory)
{
    std::vector<EditorSession> sessions;
    std::error_code            ec;
    std::vector<fs::path>      files;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == ".json")
            files.push_back(it->path());
    for (const fs::path& file : files) {
        const std::optional<std::string> text = Vfs::ReadText(file);
        const Json                       j    = text ? Json::parse(*text, nullptr, false) : Json();
        try {
            EditorSession s{.process = j.at("process").get<std::uint64_t>(),
                            .project = PathFromUtf8(j.at("project").get<std::string>()),
                            .port    = j.value("port", std::uint16_t{0}),
                            .token   = j.value("token", std::string()),
                            .file    = file};
            if (ProcessRunning(s.process))
                sessions.push_back(std::move(s));
            else
                fs::remove(file, ec); // it crashed
        } catch (const Json::exception&) { // not one of ours
        }
    }
    std::ranges::sort(sessions, {}, &EditorSession::process);
    return sessions;
}

// --- Server --------------------------------------------------------------------------------------

struct Server::Impl {
    struct Client {
        Socket            socket;
        std::string       in, out;
        Reply             reply;
        bool              waiting = false; // for reply.poll
        bool              done    = false; // answered: closed once `out` is sent
        Clock::time_point since   = Clock::now();
    };

    fs::path            project, directory, file;
    Socket              listener;
    std::uint16_t       port = 0;
    std::string         token;
    std::vector<Client> clients;

    bool Announce(std::string* error)
    {
        std::error_code ec;
        fs::create_directories(directory, ec);
        fs::permissions(directory, fs::perms::owner_all, ec); // (Windows: %APPDATA% is the user's own)
        Json j{{"process", CurrentProcessId()}, {"project", PathToUtf8(project)}};
        if (port != 0) {
            j["port"]  = port;
            j["token"] = token;
        }
        fs::path temporary = file;
        temporary += ".new";
        fs::remove(temporary, ec);
        if (!WritePrivateFile(temporary, j.dump(2) + '\n', error))
            return false;
        fs::rename(temporary, file, ec);
        if (ec) {
            if (error)
                *error = "cannot write '" + PathToUtf8(file) + "': " + ec.message();
            fs::remove(temporary, ec);
            return false;
        }
        return true;
    }

    bool Listen(std::string* error)
    {
        const auto fail = [&](const char* what) {
            if (error)
                *error = std::string("cannot open a local port (") + what + ")";
            listener.Close();
            return false;
        };
        if (!StartSockets())
            return fail("no network");
        listener = Socket(socket(AF_INET, SOCK_STREAM, 0));
        if (!listener)
            return fail("socket");
        Prepare(listener.Get());
#ifdef _WIN32
        const BOOL alone = TRUE; // nobody else may take the same port
        setsockopt(listener.Get(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&alone), sizeof(alone));
#endif
        sockaddr_in address = Loopback(0);
        socklen_t   size    = sizeof(address);
        if (bind(listener.Get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0)
            return fail("bind");
        if (listen(listener.Get(), 8) != 0)
            return fail("listen");
        if (getsockname(listener.Get(), reinterpret_cast<sockaddr*>(&address), &size) != 0)
            return fail("name");
        port = ntohs(address.sin_port);
        try {
            token = RandomToken();
        } catch (const std::exception& e) {
            return fail(e.what());
        }
        return true;
    }

    static void Answer(Client& client, const Json& answer)
    {
        client.out     = Line(answer);
        client.done    = true;
        client.waiting = false;
        client.reply   = {};
    }

    void Start(Client& client, const std::string& request, const Handler& handler)
    {
        const Json j = Json::parse(request, nullptr, false);
        if (!j.is_object() || !j.contains("token") || !j["token"].is_string() || !SameToken(j["token"].get_ref<const std::string&>(), token) ||
            !j.contains("command") || !j["command"].is_string()) {
            ENGINE_WARN("Remote control: refused a request without the right token");
            client.done = true; // no answer: nothing to learn from it
            return;
        }
        try {
            client.reply = handler(j["command"].get<std::string>(), j.value("arguments", Json::object()));
        } catch (const std::exception& e) {
            Answer(client, {{"error", e.what()}});
            return;
        }
        client.waiting = static_cast<bool>(client.reply.poll);
        if (!client.waiting)
            Answer(client, {{"result", std::move(client.reply.result)}});
    }
};

Server::Server(fs::path project, fs::path directory) : m_Impl(std::make_unique<Impl>())
{
    std::error_code ec;
    m_Impl->project   = fs::weakly_canonical(project, ec);
    m_Impl->directory = std::move(directory);
    m_Impl->file      = m_Impl->directory / (std::to_string(CurrentProcessId()) + ".json");
    if (std::string error; !m_Impl->Announce(&error))
        ENGINE_WARN("Command line tools will not see this editor: {}", error);
}

Server::~Server()
{
    std::error_code ec;
    fs::remove(m_Impl->file, ec);
}

bool Server::Enabled() const { return static_cast<bool>(m_Impl->listener); }

bool Server::SetEnabled(bool enabled, std::string* error)
{
    if (enabled == Enabled())
        return true;
    if (enabled && m_Impl->Listen(error) && m_Impl->Announce(error)) {
        ENGINE_INFO("Remote control is on (port {}, only this computer)", m_Impl->port);
        return true;
    }
    m_Impl->listener.Close();
    m_Impl->clients.clear();
    m_Impl->port = 0;
    m_Impl->token.clear();
    if (enabled) {
        (void)m_Impl->Announce(nullptr);
        return false;
    }
    ENGINE_INFO("Remote control is off");
    return m_Impl->Announce(error);
}

std::size_t Server::Poll(const Handler& handler)
{
    if (!Enabled())
        return 0;
    std::size_t started = 0;
    for (std::size_t accepted = 0; accepted < kMaxClients; ++accepted) { // the others next time
        Socket socket(accept(m_Impl->listener.Get(), nullptr, nullptr));
        if (!socket)
            break;
        if (m_Impl->clients.size() >= kMaxClients) { // instead of the oldest that has not said anything useful yet
            const auto silent = std::ranges::find_if(m_Impl->clients, [](const Impl::Client& c) { return !c.waiting && !c.done; });
            if (silent == m_Impl->clients.end())
                continue; // closed
            m_Impl->clients.erase(silent);
        }
        Prepare(socket.Get());
        m_Impl->clients.push_back({});
        m_Impl->clients.back().socket = std::move(socket);
    }
    // A handler may switch remote control off: the clients are gone then.
    std::vector<Impl::Client> clients = std::exchange(m_Impl->clients, {});
    std::erase_if(clients, [&](Impl::Client& client) {
        if (!client.done && !client.waiting) {
            const bool        open = client.socket.Read(client.in);
            const std::size_t end  = client.in.find('\n');
            if (end == std::string::npos)
                return !open || client.in.size() > kMaxMessage || Clock::now() - client.since > kRequestTime;
            m_Impl->Start(client, client.in.substr(0, end), handler);
            ++started;
        } else if (client.waiting) {
            if (std::string more; !client.socket.Read(more) || more.size() > kMaxMessage)
                return true; // nobody waits for the answer any more
            try {
                if (client.reply.poll(client.reply.result))
                    Impl::Answer(client, {{"result", std::move(client.reply.result)}});
            } catch (const std::exception& e) {
                Impl::Answer(client, {{"error", e.what()}});
            }
        }
        return client.done && (!client.socket.Write(client.out) || client.out.empty());
    });
    if (Enabled())
        std::ranges::move(clients, std::back_inserter(m_Impl->clients));
    return started;
}

// --- Client --------------------------------------------------------------------------------------

Json CallEditor(const EditorSession& session, const std::string& command, const Json& arguments, std::chrono::milliseconds timeout)
{
    const auto unreachable = [] { return Failure("the editor cannot be reached (is it still running?)"); };
    if (!StartSockets())
        throw Failure("no network");
    Socket connection(socket(AF_INET, SOCK_STREAM, 0));
    if (!connection)
        throw unreachable();
    const sockaddr_in address = Loopback(session.port);
    if (connect(connection.Get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0)
        throw unreachable();
    Prepare(connection.Get());

    const Clock::time_point end = Clock::now() + timeout;
    std::string             out = Line({{"token", session.token}, {"command", command}, {"arguments", arguments}}), in;
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - Clock::now()).count();
        if (left <= 0)
            throw Failure(std::format("the editor did not answer within {} seconds", timeout.count() / 1000));
        WaitFor(connection.Get(), !out.empty(), static_cast<int>(std::min<long long>(left, 1000)));
        if (!out.empty()) {
            if (!connection.Write(out))
                throw Failure("the editor closed the connection");
            continue;
        }
        const bool open = connection.Read(in);
        if (const std::size_t line = in.find('\n'); line != std::string::npos) {
            Json answer = Json::parse(in.substr(0, line), nullptr, false);
            if (!answer.is_object())
                throw Failure("the editor's answer cannot be read");
            if (const auto error = answer.find("error"); error != answer.end())
                throw Failure(error->is_string() ? error->get<std::string>() : error->dump());
            return answer.value("result", Json());
        }
        if (!open)
            throw Failure("the editor closed the connection without an answer");
        if (in.size() > 4 * kMaxMessage)
            throw Failure("the editor's answer is too large");
    }
}

} // namespace Engine::Automation
