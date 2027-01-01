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

#include "shell.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

#include "devices.h"

namespace {

FILE *logFile;

// Nothing is kept: VICE has no devices.json.
struct NoStore final : IecScanStore {
    void forgetPhysical(uint8_t) override {}
    void recordPhysical(uint8_t, const char *, const char *) override {}
    void recordVirtualDisabled(uint8_t) override {}
    const char *virtualTypeLabel(uint8_t) override { return "Meatloaf"; }
    bool save() override { return false; }
};

FILE *openUtf8(const char *path)
{
#ifdef _WIN32
    std::vector<wchar_t> wide(strlen(path) + 1);
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wide.data(), (int)wide.size());
    return _wfopen(wide.data(), L"w");
#else
    return fopen(path, "w");
#endif
}

// Words end at spaces. One that starts with a " goes on to the next ".
std::vector<std::string> splitWords(const char *line)
{
    std::vector<std::string> words;
    for (;;) {
        line += strspn(line, " \t");
        if (!*line) return words;
        bool quoted = *line == '"';
        if (quoted) line++;
        size_t length = strcspn(line, quoted ? "\"" : " \t");
        words.emplace_back(line, length);
        line += length;
        if (quoted && *line) line++;
    }
}

void iecCommand(std::vector<std::string> &words, IecPrint print)
{
    std::vector<char *> argv;
    for (std::string &word : words) argv.push_back(&word[0]);
    int argc = (int)argv.size();
    std::string what = argc > 1 ? words[1] : "";
    if (what == "scan") {
        NoStore store;
        iecScan(IEC, store, print, argc, argv.data());
    } else if (what == "state") {
        iecState(IEC, print, argc, argv.data());
    } else if (what == "send") {
        iecSend(IEC, print, argc, argv.data());
    } else {
        print("Usage: iec scan [from [to]] | state [reset] | send <text or 0xXX bytes>\r\n");
    }
}

} // namespace

std::string formatText(const char *format, va_list args)
{
    va_list again;
    va_copy(again, args);
    int length = vsnprintf(nullptr, 0, format, again);
    va_end(again);
    if (length <= 0) return "";
    std::string text((size_t)length + 1, '\0');
    vsnprintf(&text[0], text.size(), format, args);
    text.pop_back();
    return text;
}

std::string shellStart(const char *logPath)
{
    shellStop();
    if (!logPath) return "";
    logFile = openUtf8(logPath);
    if (logFile) return "";
    return std::string("cannot write ") + logPath + ": " + strerror(errno);
}

void shellStop()
{
    if (logFile) fclose(logFile);
    logFile = nullptr;
}

void serialPrintf(const char *format, ...)
{
    if (!logFile) return;
    va_list args;
    va_start(args, format);
    std::string text = formatText(format, args);
    va_end(args);
    // The file has the line ends of this computer.
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    fwrite(text.data(), 1, text.size(), logFile);
    if (text.find('\n') != std::string::npos) fflush(logFile);
}

void shellRun(const char *line, IecPrint print)
{
    std::vector<std::string> words = splitWords(line);
    if (words.empty()) return;
    if (words[0] == "iec") {
        iecCommand(words, print);
    } else if (words[0] == "baud") {
        print("this console is VICE, it has no baud rate\r\n");
    } else if (words[0] == "help") {
        print("help                             Lists the commands\r\n"
              "iec scan [from [to]]             Looks for devices on the serial bus\r\n"
              "iec state [reset]                Shows the state of the bus and its counters\r\n"
              "iec send <text or 0xXX bytes>    Sends bytes to the computer on SRQ\r\n"
              "baud                             This console has no baud rate\r\n"
              "exit                             Closes the connection\r\n");
    } else {
        print("Unrecognized command\r\n");
    }
}
