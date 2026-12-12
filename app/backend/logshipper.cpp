#include "logshipper.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QSettings>
#include <QSysInfo>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

#ifdef Q_OS_WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <process.h>
typedef SOCKET ship_socket_t;
#define SHIP_INVALID_SOCKET INVALID_SOCKET
#define ship_close closesocket
#define ship_getpid _getpid
#else
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/select.h>
#include <netdb.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
typedef int ship_socket_t;
#define SHIP_INVALID_SOCKET (-1)
#define ship_close ::close
#define ship_getpid getpid
#endif

namespace LogShipper {

namespace {

const char* k_DefaultPort = "48100";
const size_t k_MaxQueuedBytes = 16 * 1024 * 1024;
const size_t k_MaxBatchBytes = 64 * 1024;

std::mutex s_Lock;
std::condition_variable s_Cv;
std::deque<std::string> s_Queue;
size_t s_QueuedBytes = 0;
size_t s_Dropped = 0;

// Targets as "host" or "host:port" / "[v6]:port". Guarded by s_Lock.
QStringList s_EnvTargets;
QString s_Preferred;
QStringList s_SettingsTargets;
bool s_Reconnect = false;

std::atomic<bool> s_Running {false};
std::thread s_Thread;
qint64 s_StartTime = QDateTime::currentSecsSinceEpoch();

void splitHostPort(const QString& target, std::string& host, std::string& port)
{
    QString h = target.trimmed();
    QString p = k_DefaultPort;
    if (h.startsWith('[')) {
        int end = h.indexOf(']');
        if (end > 0) {
            if (h.mid(end + 1).startsWith(':')) {
                p = h.mid(end + 2);
            }
            h = h.mid(1, end - 1);
        }
    }
    else if (h.count(':') == 1) {
        p = h.section(':', 1);
        h = h.section(':', 0, 0);
    }
    host = h.toStdString();
    port = p.toStdString();
}

bool setBlocking(ship_socket_t s, bool blocking)
{
#ifdef Q_OS_WIN32
    u_long mode = blocking ? 0 : 1;
    return ioctlsocket(s, FIONBIO, &mode) == 0;
#else
    int flags = fcntl(s, F_GETFL, 0);
    if (flags < 0) return false;
    return fcntl(s, F_SETFL, blocking ? (flags & ~O_NONBLOCK) : (flags | O_NONBLOCK)) == 0;
#endif
}

ship_socket_t connectTo(const QString& target)
{
    std::string host, port;
    splitHostPort(target, host, port);
    if (host.empty()) {
        return SHIP_INVALID_SOCKET;
    }

    addrinfo hints = {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || res == nullptr) {
        return SHIP_INVALID_SOCKET;
    }

    ship_socket_t result = SHIP_INVALID_SOCKET;
    for (addrinfo* ai = res; ai != nullptr && result == SHIP_INVALID_SOCKET; ai = ai->ai_next) {
        ship_socket_t s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == SHIP_INVALID_SOCKET) {
            continue;
        }
        setBlocking(s, false);
        connect(s, ai->ai_addr, (int)ai->ai_addrlen);

        fd_set wfds, efds;
        FD_ZERO(&wfds);
        FD_ZERO(&efds);
        FD_SET(s, &wfds);
        FD_SET(s, &efds);
        timeval tv = { 3, 0 };
        int err = 0;
        socklen_t len = sizeof(err);
        if (select((int)s + 1, nullptr, &wfds, &efds, &tv) > 0 && FD_ISSET(s, &wfds) &&
                getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&err, &len) == 0 && err == 0) {
            setBlocking(s, true);
#ifdef Q_OS_WIN32
            DWORD timeout = 5000;
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&timeout, sizeof(timeout));
#else
            timeval stv = { 5, 0 };
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof(stv));
#endif
            result = s;
        }
        else {
            ship_close(s);
        }
    }
    freeaddrinfo(res);
    return result;
}

bool sendAll(ship_socket_t s, const char* data, size_t len)
{
    while (len > 0) {
#if defined(MSG_NOSIGNAL)
        int sent = (int)send(s, data, (int)len, MSG_NOSIGNAL);
#else
        int sent = (int)send(s, data, (int)len, 0);
#endif
        if (sent <= 0) {
            return false;
        }
        data += sent;
        len -= sent;
    }
    return true;
}

QStringList targetsInOrder()
{
    std::lock_guard<std::mutex> lk(s_Lock);
    QStringList out = s_EnvTargets;
    if (!s_Preferred.isEmpty()) {
        out << s_Preferred;
    }
    out << s_SettingsTargets;
    out.removeDuplicates();
    return out;
}

void senderThread()
{
#ifdef Q_OS_WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#elif !defined(MSG_NOSIGNAL)
    signal(SIGPIPE, SIG_IGN);
#endif

    const std::string header =
            QString("MLFIX-LOG 1 name=%1 start=%2 pid=%3 version=%4\n")
                .arg(QSysInfo::machineHostName().replace(' ', '_'))
                .arg(s_StartTime)
                .arg(ship_getpid())
                .arg(VERSION_STR)
                .toStdString();

    ship_socket_t sock = SHIP_INVALID_SOCKET;
    QString connectedTo;
    int backoffSecs = 2;

    while (s_Running) {
        if (sock != SHIP_INVALID_SOCKET) {
            std::lock_guard<std::mutex> lk(s_Lock);
            if (s_Reconnect) {
                s_Reconnect = false;
                if (!s_Preferred.isEmpty() && s_Preferred != connectedTo && s_EnvTargets.isEmpty()) {
                    ship_close(sock);
                    sock = SHIP_INVALID_SOCKET;
                }
            }
        }

        if (sock == SHIP_INVALID_SOCKET) {
            for (const QString& target : targetsInOrder()) {
                if (!s_Running) break;
                sock = connectTo(target);
                if (sock != SHIP_INVALID_SOCKET) {
                    if (sendAll(sock, header.data(), header.size())) {
                        connectedTo = target;
                        backoffSecs = 2;
                        break;
                    }
                    ship_close(sock);
                    sock = SHIP_INVALID_SOCKET;
                }
            }
            if (sock == SHIP_INVALID_SOCKET) {
                std::unique_lock<std::mutex> lk(s_Lock);
                s_Cv.wait_for(lk, std::chrono::seconds(backoffSecs), [] { return !s_Running || s_Reconnect; });
                s_Reconnect = false;
                backoffSecs = (std::min)(backoffSecs * 2, 30);
                continue;
            }
        }

        // Copy a batch out without removing it, so a failed send doesn't lose it
        std::string batch;
        size_t count = 0;
        {
            std::unique_lock<std::mutex> lk(s_Lock);
            s_Cv.wait_for(lk, std::chrono::seconds(1), [] { return !s_Running || !s_Queue.empty() || s_Reconnect; });
            if (s_Dropped) {
                batch = "[moonlight-fixed log shipper: dropped " + std::to_string(s_Dropped) + " messages, queue was full]\n";
                s_Dropped = 0;
            }
            for (const auto& msg : s_Queue) {
                if (count > 0 && batch.size() + msg.size() > k_MaxBatchBytes) break;
                batch += msg;
                count++;
            }
        }
        if (batch.empty()) {
            continue;
        }
        if (sendAll(sock, batch.data(), batch.size())) {
            std::lock_guard<std::mutex> lk(s_Lock);
            for (size_t i = 0; i < count && !s_Queue.empty(); i++) {
                s_QueuedBytes -= s_Queue.front().size();
                s_Queue.pop_front();
            }
        }
        else {
            ship_close(sock);
            sock = SHIP_INVALID_SOCKET;
        }
    }

    if (sock != SHIP_INVALID_SOCKET) {
        ship_close(sock);
    }
}

}

void enqueue(const QString& message)
{
    std::string utf8 = message.toStdString();
    if (utf8.empty()) {
        return;
    }
    if (utf8.back() != '\n') {
        utf8 += '\n';
    }
    {
        std::lock_guard<std::mutex> lk(s_Lock);
        s_QueuedBytes += utf8.size();
        s_Queue.push_back(std::move(utf8));
        while (s_QueuedBytes > k_MaxQueuedBytes && s_Queue.size() > 1) {
            s_QueuedBytes -= s_Queue.front().size();
            s_Queue.pop_front();
            s_Dropped++;
        }
    }
    s_Cv.notify_one();
}

void start()
{
    if (s_Running.exchange(true)) {
        return;
    }

    QStringList envTargets;
    QString env = qEnvironmentVariable("MOONLIGHT_LOG_SERVER");
    if (!env.isEmpty()) {
        envTargets = env.split(',', Qt::SkipEmptyParts);
    }

    // Paired hosts, as ComputerManager stores them (computermanager.cpp / nvcomputer.cpp)
    QStringList settingsTargets;
    QSettings settings;
    int hosts = settings.beginReadArray("hosts");
    for (int i = 0; i < hosts; i++) {
        settings.setArrayIndex(i);
        for (const char* key : { "manualaddress", "localaddress", "remoteaddress", "ipv6address" }) {
            QString addr = settings.value(key).toString();
            if (!addr.isEmpty()) {
                settingsTargets << (addr.contains(':') ? "[" + addr + "]" : addr);
            }
        }
    }
    settings.endArray();

    {
        std::lock_guard<std::mutex> lk(s_Lock);
        s_EnvTargets = envTargets;
        s_SettingsTargets = settingsTargets;
    }

    s_Thread = std::thread(senderThread);
}

void preferTarget(const QString& address)
{
    if (address.isEmpty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lk(s_Lock);
        QString target = address.contains(':') ? "[" + address + "]" : address;
        if (s_Preferred == target) {
            return;
        }
        s_Preferred = target;
        s_Reconnect = true;
    }
    s_Cv.notify_one();
}

void stop(int timeoutMs)
{
    if (!s_Running) {
        return;
    }
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        {
            std::lock_guard<std::mutex> lk(s_Lock);
            if (s_Queue.empty()) break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    s_Running = false;
    s_Cv.notify_all();
    if (s_Thread.joinable()) {
        s_Thread.join();
    }
}

}
