// Meatloaf - A Commodore 64/128 multi-device emulator
// https://github.com/idolpx/meatloaf
// Copyright(C) 2027 James Johnston
//
// Meatloaf is free software : you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// Meatloaf is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with Meatloaf. If not, see <http://www.gnu.org/licenses/>.

// One client at a time, as on a board. No call here waits for the network:
// that would stop VICE. Between two of them the task always sleeps, or a client
// that sends without end would keep Meatloaf's time from moving.

#include "tcp_console.h"

#include <cerrno>
#include <cstring>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#include "shell.h"
#include "tasks.h"

namespace {

constexpr char PROMPT[] = "meatloaf[/]# ";
constexpr size_t MAX_LINE = 1024;
constexpr size_t MAX_UNSENT = 64 * 1024;
constexpr uint64_t PAUSE_NS = 1000000;

// Where in a telnet command the input is (RFC 854).
enum class Telnet { Text, Command, Option, Parameters, ParametersCommand };

// Kept when a reset of the computer starts the task anew.
struct {
    int listener = -1, client = -1;     // a socket of Windows fits, too
    std::string unsent;
    std::string line;
    bool tooLong, firstLine, afterCR;
    bool running;                       // a command
    Telnet telnet;
} console;

#ifdef _WIN32
int lastError() { return WSAGetLastError(); }
bool wouldBlock() { return lastError() == WSAEWOULDBLOCK; }
bool portInUse() { return lastError() == WSAEADDRINUSE || lastError() == WSAEACCES; }
void closeSocket(int s) { closesocket((SOCKET)s); }
std::string errorText() { return "error " + std::to_string(lastError()); }

void prepare(int s)
{
    u_long on = 1;
    ioctlsocket((SOCKET)s, FIONBIO, &on);
}
#else
bool wouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
bool portInUse() { return errno == EADDRINUSE; }
void closeSocket(int s) { close(s); }
std::string errorText() { return strerror(errno); }

// Never waits, and is not handed on to programs that VICE starts.
void prepare(int s)
{
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    fcntl(s, F_SETFD, FD_CLOEXEC);
}
#endif

void setOption(int s, int level, int option)
{
    int on = 1;
    setsockopt(s, level, option, (const char *)&on, sizeof on);
}

void disconnect()
{
    if (console.client >= 0) closeSocket(console.client);
    console.client = -1;
}

void sendUnsent()
{
    size_t sent = 0;
    while (sent < console.unsent.size()) {
        auto n = send(console.client, console.unsent.data() + sent,
                      (int)(console.unsent.size() - sent), MSG_NOSIGNAL);
        if (n < 0) {
            if (!wouldBlock()) {
                disconnect();
                return;
            }
            break;
        }
        sent += (size_t)n;
    }
    console.unsent.erase(0, sent);
}

// The client can be gone afterwards.
void print(const char *format, ...)
{
    if (console.client < 0) return;
    va_list args;
    va_start(args, format);
    console.unsent += formatText(format, args);
    va_end(args);
    sendUnsent();
    if (console.client >= 0 && console.unsent.size() > MAX_UNSENT) {
        serialPrintf("TCP console: disconnected, the client does not read\r\n");
        disconnect();
    }
}

// Any page in a browser can send a request to a port of this computer, and the
// lines after the first would run as commands.
bool isWebRequest(const std::string &line)
{
    for (const char *end : { " HTTP/1.0", " HTTP/1.1" }) {
        size_t length = strlen(end);
        if (line.size() >= length && !line.compare(line.size() - length, length, end)) return true;
    }
    return false;
}

void endLine()
{
    std::string line;
    line.swap(console.line);
    bool tooLong = console.tooLong, first = console.firstLine;
    console.tooLong = console.firstLine = false;

    if (first && isWebRequest(line)) {
        serialPrintf("TCP console: web request refused\r\n");
        disconnect();
        return;
    }
    size_t start = line.find_first_not_of(' ');
    if (start != std::string::npos) line = line.substr(start, line.find_last_not_of(' ') + 1 - start);
    if (line == "exit") {
        disconnect();
        return;
    }
    if (tooLong) {
        print("line too long\r\n");
    } else {
        console.running = true;
        shellRun(line.c_str(), print);
        console.running = false;
    }
    print("%s", PROMPT);
    mlSleepNs(PAUSE_NS);
}

void addToLine(char c)
{
    bool afterCR = console.afterCR;
    console.afterCR = c == '\r';
    if (c == '\0' || (c == '\n' && afterCR)) return;
    if (c == '\r' || c == '\n') {
        endLine();
        return;
    }
    console.line += c;
    if (console.line.size() > MAX_LINE) {
        console.tooLong = true;
        console.line.erase(0, MAX_LINE / 2);    // the end tells a web request
    }
}

void receiveByte(uint8_t c)
{
    constexpr uint8_t SE = 240, SB = 250, WILL = 251, IAC = 255;
    switch (console.telnet) {
    case Telnet::Text:
        if (c == IAC) console.telnet = Telnet::Command;
        else addToLine((char)c);
        break;
    case Telnet::Command:
        console.telnet = c == SB ? Telnet::Parameters
                         : c >= WILL && c != IAC ? Telnet::Option : Telnet::Text;
        break;
    case Telnet::Option:
        console.telnet = Telnet::Text;
        break;
    case Telnet::Parameters:
        if (c == IAC) console.telnet = Telnet::ParametersCommand;
        break;
    case Telnet::ParametersCommand:
        console.telnet = c == SE ? Telnet::Text : Telnet::Parameters;
        break;
    }
}

void receive()
{
    char data[1024];
    auto n = recv(console.client, data, sizeof data, 0);
    if (n < 0 && wouldBlock()) return;
    if (n <= 0) {
        disconnect();
        return;
    }
    for (int i = 0; i < (int)n && console.client >= 0; i++) receiveByte((uint8_t)data[i]);
}

void acceptClient()
{
    int s = (int)accept(console.listener, nullptr, nullptr);
    if (s < 0) return;
    prepare(s);
    setOption(s, IPPROTO_TCP, TCP_NODELAY);
#ifdef SO_NOSIGPIPE
    setOption(s, SOL_SOCKET, SO_NOSIGPIPE);
#endif
    console.client = s;
    console.unsent.clear();
    console.line.clear();
    console.tooLong = console.afterCR = console.running = false;
    console.firstLine = true;
    console.telnet = Telnet::Text;
    print("Welcome to Meatloaf!\r\n\r\n%s", PROMPT);
}

} // namespace

std::string tcpConsoleOpen(int port, bool remoteAccess)
{
#ifdef _WIN32
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    int s = (int)socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(remoteAccess ? INADDR_ANY : INADDR_LOOPBACK);
    address.sin_port = htons((uint16_t)port);
    if (s >= 0) {
        prepare(s);
#ifdef _WIN32
        setOption(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE);
#else
        setOption(s, SOL_SOCKET, SO_REUSEADDR);     // not in use by what has ended
#endif
    }
    socklen_t size = sizeof address;
    if (s < 0 || bind(s, (sockaddr *)&address, sizeof address) != 0 || listen(s, 4) != 0
        || getsockname(s, (sockaddr *)&address, &size) != 0) {
        std::string text = "TCP port " + std::to_string(port)
                           + (portInUse() ? " is in use" : " cannot be opened: " + errorText());
        if (s >= 0) closeSocket(s);
#ifdef _WIN32
        WSACleanup();
#endif
        return text;
    }
    console.listener = s;
    return std::string("TCP console on ") + (remoteAccess ? "0.0.0.0:" : "127.0.0.1:")
           + std::to_string(ntohs(address.sin_port))
           + (remoteAccess ? ", open to other computers" : "");
}

void tcpConsoleClose()
{
    if (console.listener < 0) return;
    disconnect();
    closeSocket(console.listener);
    console.listener = -1;
#ifdef _WIN32
    WSACleanup();
#endif
}

void tcpConsoleRun()
{
    if (console.running) {
        console.running = false;
        print("\r\n%s", PROMPT);
    }
    while (console.listener >= 0) {
        if (console.client < 0) {
            mlWaitSocket(console.listener, false);
            acceptClient();
        } else {
            if (console.unsent.empty()) mlWaitSocket(console.client, false);
            else sendUnsent();
            if (console.client >= 0) receive();
        }
        mlSleepNs(PAUSE_NS);
    }
}
