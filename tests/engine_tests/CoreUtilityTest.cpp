// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <fstream>
#include <functional>
#include <limits>
#include <mutex>
#include <thread>
#include <vector>

#include "Tools/testaudio/TestAudio.h"
#include "Common/platform/ChildProcess.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Process.h"
#include "Common/util/CrashDump.h"
#include "Common/util/Zip.h"
#include "Server/Support/ZipWriter.h"
#include "Tools/camelcli/ScanBenchData.h"
#include "TestUtil.h"
// after windows.h, which TestUtil.h includes
#if defined(_WIN32)
#include <dbghelp.h>
#include <psapi.h>
#include <tlhelp32.h>
#else
#include <cstdlib>
#include <sys/resource.h>
#include <unistd.h>
#endif

using namespace camel;
using namespace camel::audio;

namespace {

TEST(TestAudio, SignalIsDeterministicAndBoundedForSupportedDepths) {
    for (auto bits : {16u, 24u}) {
        testaudio::GenSpec spec{"unit-signal", 48000, bits, 2, 0.01};
        const auto first = testaudio::makeSignal(spec);
        EXPECT_EQ(first, testaudio::makeSignal(spec));
        EXPECT_EQ(first.size(), 960u);
        const int32_t minimum = -(int32_t(1) << (bits - 1));
        const int32_t maximum = (int32_t(1) << (bits - 1)) - 1;
        for (auto sample : first) {
            ASSERT_GE(sample, minimum);
            ASSERT_LE(sample, maximum);
        }
        spec.seconds = 0;
        EXPECT_TRUE(testaudio::makeSignal(spec).empty());
    }
}

TEST(TestAudio, InvalidSignalParametersAreRejected) {
    const testaudio::GenSpec valid{"invalid-signal", 48000, 16, 2, 0.01};
    for (auto bits : {0u, 3u, 33u}) {
        auto spec = valid;
        spec.bits = bits;
        EXPECT_THROW(testaudio::makeSignal(spec), std::invalid_argument);
    }
    for (auto channels : {0u, 9u}) {
        auto spec = valid;
        spec.channels = channels;
        EXPECT_THROW(testaudio::makeSignal(spec), std::invalid_argument);
    }
    for (auto seconds : {-1.0, std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()}) {
        auto spec = valid;
        spec.seconds = seconds;
        EXPECT_THROW(testaudio::makeSignal(spec), std::invalid_argument);
    }
    auto spec = valid;
    spec.sampleRate = 0;
    EXPECT_THROW(testaudio::makeSignal(spec), std::invalid_argument);
}

TEST(TestAudio, GeneratedFlacHasExactSamplesAndVerifiedMd5) {
    for (auto bits : {16u, 24u}) {
        const auto file = testutil::tempDir() / ("generated-unit-" + std::to_string(bits) + ".flac");
        testaudio::GenSpec spec{"unit", 48000, bits, 2, 0.01};
        testaudio::writeFlac(file, spec);
        auto reference = testaudio::referenceDecode(file);
        ASSERT_TRUE(reference.error.empty()) << reference.error;
        EXPECT_TRUE(reference.md5Checked);
        EXPECT_TRUE(reference.md5Ok);
        EXPECT_EQ(reference.samples, testaudio::makeSignal(spec));
        spec.md5 = false;
        testaudio::writeFlac(file, spec);
        reference = testaudio::referenceDecode(file);
        EXPECT_FALSE(reference.info.md5);
        EXPECT_FALSE(reference.md5Checked);
        EXPECT_FALSE(reference.md5Ok);
        EXPECT_EQ(reference.samples, testaudio::makeSignal(spec));
        std::filesystem::remove(file);
    }
}

TEST(TestAudio, InvalidCorruptionFractionsAndMissingInputsAreRejected) {
    const auto source = testutil::testFile("24-96k");
    const auto destination = testutil::tempDir() / "corruption-boundary.flac";
    for (double fraction : {-0.1, 1.1, std::numeric_limits<double>::quiet_NaN()}) {
        EXPECT_THROW(testaudio::writeTruncated(source, destination, fraction), std::invalid_argument);
        EXPECT_THROW(testaudio::writeCorrupted(source, destination, fraction), std::invalid_argument);
    }
    EXPECT_THROW(testaudio::writeTruncated(source.parent_path() / "missing-unit-input", destination), std::runtime_error);
    testaudio::writeTruncated(source, destination, 0);
    EXPECT_EQ(std::filesystem::file_size(destination), 0u);
    EXPECT_FALSE(testaudio::referenceDecode(destination).error.empty());
    std::filesystem::remove(destination);
}

#if defined(_WIN32)
TEST(CrashDump, UnhandledChildExceptionCreatesDump) {
    constexpr wchar_t marker[] = L"CAMELPLAYER_CRASHDUMP_TEST_CHILD";
    wchar_t childDirectory[32768];
    const DWORD length = GetEnvironmentVariableW(marker, childDirectory, DWORD(std::size(childDirectory)));
    if (length && length < std::size(childDirectory)) {
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
        installCrashDumps(childDirectory);
        RaiseException(0xE0424242, EXCEPTION_NONCONTINUABLE, 0, nullptr);
        FAIL() << "Unhandled exception unexpectedly returned";
        return;
    }
    const auto directory = testutil::tempDir() / "crashdump-unit-test";
    std::filesystem::create_directories(directory);
    for (const auto& entry : std::filesystem::directory_iterator(directory)) std::filesystem::remove(entry.path());
    ASSERT_TRUE(SetEnvironmentVariableW(marker, directory.c_str()));
    wchar_t executable[32768];
    ASSERT_NE(GetModuleFileNameW(nullptr, executable, DWORD(std::size(executable))), 0u);
    std::wstring command = L"\"" + std::wstring(executable) +
                           L"\" --gtest_filter=CrashDump.UnhandledChildExceptionCreatesDump --gtest_catch_exceptions=0";
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    const BOOL created = CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                                        &startup, &process);
    SetEnvironmentVariableW(marker, nullptr);
    ASSERT_TRUE(created);
    const DWORD waited = WaitForSingleObject(process.hProcess, 15000);
    if (waited != WAIT_OBJECT_0) {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 5000);
    }
    DWORD exitCode = 0;
    EXPECT_TRUE(GetExitCodeProcess(process.hProcess, &exitCode));
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    ASSERT_EQ(waited, WAIT_OBJECT_0);
    EXPECT_EQ(exitCode, 0xE0424242u);
    size_t dumps = 0;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        if (entry.path().extension() != L".dmp") continue;
        ++dumps;
        std::ifstream dump(entry.path(), std::ios::binary);
        char signature[4]{};
        dump.read(signature, sizeof signature);
        EXPECT_EQ(std::string(signature, sizeof signature), "MDMP");
        EXPECT_GT(std::filesystem::file_size(entry.path()), 32u);
        // The dump tells the exception, and the crashed thread is among its threads.
        dump.close();
        const HANDLE file = CreateFileW(entry.path().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
        ASSERT_NE(file, INVALID_HANDLE_VALUE);
        const HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        void* view = mapping ? MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0) : nullptr;
        ASSERT_NE(view, nullptr);
        void* stream = nullptr;
        ULONG size = 0;
        ASSERT_TRUE(MiniDumpReadDumpStream(view, ExceptionStream, nullptr, &stream, &size));
        const auto* exception = static_cast<const MINIDUMP_EXCEPTION_STREAM*>(stream);
        EXPECT_EQ(exception->ExceptionRecord.ExceptionCode, 0xE0424242u);
        ASSERT_TRUE(MiniDumpReadDumpStream(view, ThreadListStream, nullptr, &stream, &size));
        const auto* threads = static_cast<const MINIDUMP_THREAD_LIST*>(stream);
        EXPECT_TRUE(std::any_of(threads->Threads, threads->Threads + threads->NumberOfThreads,
                                [&](const MINIDUMP_THREAD& t) { return t.ThreadId == exception->ThreadId; }));
        UnmapViewOfFile(view);
        CloseHandle(mapping);
        CloseHandle(file);
    }
    EXPECT_EQ(dumps, 1u);
    for (const auto& entry : std::filesystem::directory_iterator(directory)) std::filesystem::remove(entry.path());
    std::filesystem::remove(directory);
}
#endif

// A fail fast, as WinUI ends the program with on an unhandled XAML exception, passes by the crash handler: the dump the
// handler of that exception writes is the only one there is.
#if defined(_WIN32)
TEST(CrashDump, ADumpWrittenBeforeAFailFastIsKept) {
    constexpr wchar_t marker[] = L"CAMELPLAYER_FAILFAST_TEST_CHILD";
    wchar_t childDirectory[32768];
    const DWORD length = GetEnvironmentVariableW(marker, childDirectory, DWORD(std::size(childDirectory)));
    if (length && length < std::size(childDirectory)) {
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
        installCrashDumps(childDirectory);
        writeCrashDump("-xaml");
        RaiseFailFastException(nullptr, nullptr, 0);
        return;
    }
    const auto directory = testutil::tempDir() / "crashdump-failfast";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    ASSERT_TRUE(SetEnvironmentVariableW(marker, directory.c_str()));
    wchar_t executable[32768];
    ASSERT_NE(GetModuleFileNameW(nullptr, executable, DWORD(std::size(executable))), 0u);
    std::wstring command = L"\"" + std::wstring(executable) +
                           L"\" --gtest_filter=CrashDump.ADumpWrittenBeforeAFailFastIsKept --gtest_catch_exceptions=0";
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    const BOOL created = CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                                        &startup, &process);
    SetEnvironmentVariableW(marker, nullptr);
    ASSERT_TRUE(created);
    const DWORD waited = WaitForSingleObject(process.hProcess, 30000);
    if (waited != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 1);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    ASSERT_EQ(waited, WAIT_OBJECT_0);
    std::vector<std::wstring> names;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) names.push_back(entry.path().filename().wstring());
    ASSERT_EQ(names.size(), 1u);
    EXPECT_TRUE(names[0].starts_with(L"crash-") && names[0].ends_with(L"-xaml.dmp"));
    std::filesystem::remove_all(directory);
}

// A data folder longer than MAX_PATH keeps its dumps there, not at a path cut at 260 characters.
TEST(CrashDump, AFolderLongerThanMaxPathGetsItsDumps) {
    constexpr wchar_t marker[] = L"CAMELPLAYER_LONGDUMP_TEST_CHILD";
    wchar_t childDirectory[32768];
    const DWORD length = GetEnvironmentVariableW(marker, childDirectory, DWORD(std::size(childDirectory)));
    if (length && length < std::size(childDirectory)) {
        installCrashDumps(childDirectory);
        writeCrashDump("-long");
        return;
    }
    const auto root =
        std::filesystem::path(L"\\\\?\\" + std::filesystem::absolute(testutil::tempDir()).wstring()) / "crashdump-long";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    auto directory = root;
    for (wchar_t letter = L'a'; letter < L'f'; ++letter) directory /= std::wstring(60, letter);
    ASSERT_GT(directory.wstring().size(), size_t{MAX_PATH});
    std::filesystem::create_directories(directory);
    ASSERT_TRUE(SetEnvironmentVariableW(marker, directory.c_str()));
    wchar_t executable[32768];
    ASSERT_NE(GetModuleFileNameW(nullptr, executable, DWORD(std::size(executable))), 0u);
    std::wstring command = L"\"" + std::wstring(executable) + L"\" --gtest_filter=CrashDump.AFolderLongerThanMaxPathGetsItsDumps";
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    const BOOL created = CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                                        &startup, &process);
    SetEnvironmentVariableW(marker, nullptr);
    ASSERT_TRUE(created);
    const DWORD waited = WaitForSingleObject(process.hProcess, 30000);
    if (waited != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 1);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    ASSERT_EQ(waited, WAIT_OBJECT_0);
    size_t dumps = 0;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) dumps += entry.path().extension() == L".dmp";
    EXPECT_EQ(dumps, 1u);
    std::filesystem::remove_all(root, ec);
}
#endif

TEST(CrashDump, StartupKeepsTheNewestFiveDumpsAndOtherFiles) {
    const auto directory = testutil::tempDir() / "crashdump-retention";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    for (int day = 1; day <= 7; ++day)
        std::ofstream(directory / ("crash-2026100" + std::to_string(day) + "-120000.dmp")) << "MDMP";
    std::ofstream(directory / "notes.txt") << "kept";
    installCrashDumps(directory);
    std::vector<std::string> left;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) left.push_back(entry.path().filename().string());
    std::sort(left.begin(), left.end());
    EXPECT_EQ(left,
              (std::vector<std::string>{"crash-20261003-120000.dmp", "crash-20261004-120000.dmp", "crash-20261005-120000.dmp",
                                        "crash-20261006-120000.dmp", "crash-20261007-120000.dmp", "notes.txt"}));
    std::filesystem::remove_all(directory);
}

std::vector<std::wstring> dumpNames(const std::filesystem::path& directory) {
    std::vector<std::wstring> names;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        std::error_code gone;
        const auto size = std::filesystem::file_size(entry.path(), gone);
        if (entry.path().extension() == L".dmp" && !gone && size > 32) names.push_back(entry.path().filename().wstring());
    }
    return names;
}

#if defined(_WIN32)
TEST(CrashDump, AbortInChildCreatesDump) {
    constexpr wchar_t marker[] = L"CAMELPLAYER_ABORTDUMP_TEST_CHILD";
    wchar_t childDirectory[32768];
    const DWORD length = GetEnvironmentVariableW(marker, childDirectory, DWORD(std::size(childDirectory)));
    if (length && length < std::size(childDirectory)) {
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
        installCrashDumps(childDirectory);
        std::abort();
    }
    const auto directory = testutil::tempDir() / "abortdump-unit-test";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    ASSERT_TRUE(SetEnvironmentVariableW(marker, directory.c_str()));
    wchar_t executable[32768];
    ASSERT_NE(GetModuleFileNameW(nullptr, executable, DWORD(std::size(executable))), 0u);
    std::wstring command = L"\"" + std::wstring(executable) + L"\" --gtest_filter=CrashDump.AbortInChildCreatesDump";
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    const BOOL created = CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                                        &startup, &process);
    SetEnvironmentVariableW(marker, nullptr);
    ASSERT_TRUE(created);
    const DWORD waited = WaitForSingleObject(process.hProcess, 15000);
    if (waited != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 1);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    ASSERT_EQ(waited, WAIT_OBJECT_0);
    const auto names = dumpNames(directory);
    ASSERT_EQ(names.size(), 1u);
    EXPECT_TRUE(names.front().ends_with(L"-abort.dmp"));
    std::filesystem::remove_all(directory);
}
#else
TEST(CrashDump, AbortInChildCreatesDump) {
    constexpr char marker[] = "CAMELPLAYER_ABORTDUMP_TEST_CHILD";
    if (const char* childDirectory = getenv(marker)) {
        installCrashDumps(childDirectory);
        std::abort();
    }
    const auto directory = testutil::tempDir() / "abortdump-unit-test";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    ASSERT_EQ(setenv(marker, directory.c_str(), 1), 0);
    const auto finished =
        platform::runForItsOutput("\"" + utf8Of(platform::programPath()) + "\" --gtest_filter=CrashDump.AbortInChildCreatesDump");
    unsetenv(marker);
    ASSERT_TRUE(finished);
    const auto names = dumpNames(directory);
    ASSERT_EQ(names.size(), 1u);
    EXPECT_TRUE(names.front().ends_with(L"-abort.dmp"));
    std::filesystem::remove_all(directory);
}
#endif

// A crash inside HeapAlloc leaves the heap's lock held, which the dump's writer needs: the process ends without its
// dump rather than waiting for it, and holding CamelPlayer's single instance, for ever.
#if defined(_WIN32)
TEST(CrashDump, ACrashThatHoldsTheHeapEndsWithoutWaitingForItsDump) {
    constexpr wchar_t marker[] = L"CAMELPLAYER_HEAPDUMP_TEST_CHILD";
    wchar_t childDirectory[32768];
    const DWORD length = GetEnvironmentVariableW(marker, childDirectory, DWORD(std::size(childDirectory)));
    if (length && length < std::size(childDirectory)) {
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
        installCrashDumps(childDirectory, std::chrono::seconds(2));
        HeapLock(GetProcessHeap());
        std::abort();
    }
    const auto directory = testutil::tempDir() / "heapdump-unit-test";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    ASSERT_TRUE(SetEnvironmentVariableW(marker, directory.c_str()));
    wchar_t executable[32768];
    ASSERT_NE(GetModuleFileNameW(nullptr, executable, DWORD(std::size(executable))), 0u);
    std::wstring command =
        L"\"" + std::wstring(executable) + L"\" --gtest_filter=CrashDump.ACrashThatHoldsTheHeapEndsWithoutWaitingForItsDump";
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    const BOOL created = CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                                        &startup, &process);
    SetEnvironmentVariableW(marker, nullptr);
    ASSERT_TRUE(created);
    const DWORD waited = WaitForSingleObject(process.hProcess, 15000);
    if (waited != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 1);
    DWORD exitCode = 0;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    EXPECT_EQ(waited, WAIT_OBJECT_0) << "the crashed process was still waiting for its dump after 15 s";
    EXPECT_EQ(exitCode, 3u) << "the code abort() ends with";
    std::vector<DWORD> copiesLeft;
    const HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof entry;
    for (BOOL more = Process32FirstW(list, &entry); more; more = Process32NextW(list, &entry))
        if (entry.th32ParentProcessID == process.dwProcessId) copiesLeft.push_back(entry.th32ProcessID);
    CloseHandle(list);
    std::erase_if(copiesLeft, [](DWORD id) {
        const HANDLE copy = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, id);
        if (!copy) return GetLastError() == ERROR_INVALID_PARAMETER;
        const bool gone = WaitForSingleObject(copy, 5000) == WAIT_OBJECT_0;
        if (!gone) TerminateProcess(copy, 0);
        CloseHandle(copy);
        return gone;
    });
    EXPECT_TRUE(copiesLeft.empty()) << "the copy made for the dump outlived the crashed process";
    std::error_code error;
    std::filesystem::remove_all(directory, error);
}
#endif

// An entry declaring nearly 4 GB over a few bytes, as a damaged or tampered impulse-response zip or update can: it is
// refused with the documented error, and nothing near that size is allocated first. Read in a child process, whose
// peak memory is its own.
TEST(Zip, AnEntryDeclaringMoreThanItsDataCanHoldIsRefusedBeforeItIsAllocated) {
#if defined(_WIN32)
    constexpr wchar_t marker[] = L"CAMELPLAYER_ZIPSIZE_TEST_CHILD";
    wchar_t childFile[32768];
    const DWORD length = GetEnvironmentVariableW(marker, childFile, DWORD(std::size(childFile)));
    if (length && length < std::size(childFile)) {
        std::ifstream in(childFile, std::ios::binary);
        const std::string zip{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        UINT code = 1;
#else
    constexpr char marker[] = "CAMELPLAYER_ZIPSIZE_TEST_CHILD";
    if (const char* childFile = getenv(marker)) {
        std::ifstream in(childFile, std::ios::binary);
        const std::string zip{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        int code = 1;
#endif
        try {
            readZip(zip);
        } catch (const std::runtime_error&) {
            code = 0;
        } catch (...) {
            code = 2;
        }
#if defined(_WIN32)
        PROCESS_MEMORY_COUNTERS counters{};
        counters.cb = sizeof counters;
        GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof counters);
        if (code == 0 && counters.PeakPagefileUsage > size_t(256) * 1024 * 1024) code = 3;
        ExitProcess(code);
#else
        rusage usage{};
        getrusage(RUSAGE_SELF, &usage);
        if (code == 0 && size_t(usage.ru_maxrss) > size_t(256) * 1024 * 1024) code = 3;
        _exit(code);
#endif
    }
    const auto file = testutil::tempDir() / "zip-declared-size.zip";
    std::string large(size_t(1) << 20, '\0');
    for (size_t i = 0; i < large.size(); ++i) large[i] = char(i * 7 % 251);
    {
        server::ZipWriter zip(file);
        zip.add("large.bin", large);
        zip.finish();
    }
    {
        std::ifstream in(file, std::ios::binary);
        const auto entries = readZip(std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()));
        ASSERT_EQ(entries.size(), 1u);
        EXPECT_EQ(entries[0].data, large) << "an entry larger than the first output grows to its whole size";
    }
    {
        server::ZipWriter zip(file);
        zip.add("filter 48000.wav", std::string(4096, 'a'));
        zip.finish();
    }
    std::string zip;
    {
        std::ifstream in(file, std::ios::binary);
        zip.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    const auto central = zip.find(std::string("PK\x01\x02", 4));
    ASSERT_NE(central, std::string::npos);
    for (int i = 0; i < 4; ++i) zip[central + 24 + i] = char(i == 0 ? 0xFE : 0xFF); // the uncompressed size
    std::ofstream(file, std::ios::binary | std::ios::trunc) << zip;
#if defined(_WIN32)
    ASSERT_TRUE(SetEnvironmentVariableW(marker, file.c_str()));
    wchar_t executable[32768];
    ASSERT_NE(GetModuleFileNameW(nullptr, executable, DWORD(std::size(executable))), 0u);
    std::wstring command = L"\"" + std::wstring(executable) +
                           L"\" --gtest_filter=Zip.AnEntryDeclaringMoreThanItsDataCanHoldIsRefusedBeforeItIsAllocated";
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    const BOOL created = CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                                        &startup, &process);
    SetEnvironmentVariableW(marker, nullptr);
    ASSERT_TRUE(created);
    const DWORD waited = WaitForSingleObject(process.hProcess, 60000);
    if (waited != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 4);
    DWORD exitCode = 4;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
#else
    ASSERT_EQ(setenv(marker, file.c_str(), 1), 0);
    const auto finished =
        platform::runForItsOutput("\"" + utf8Of(platform::programPath()) +
                                  "\" --gtest_filter=Zip.AnEntryDeclaringMoreThanItsDataCanHoldIsRefusedBeforeItIsAllocated");
    unsetenv(marker);
    ASSERT_TRUE(finished);
    const uint32_t exitCode = finished->exitCode;
#endif
    EXPECT_EQ(exitCode, 0u) << "1: read without an error, 2: an error other than std::runtime_error, 3: more than "
                               "256 MB of memory committed on the way, 4: still reading after a minute";
    std::filesystem::remove(file);
}

// A small archive can name one megabyte of packed data many times, each time as a gigabyte: what its entries hold
// together is bounded as each entry is, before any of it is unpacked.
TEST(Zip, EntriesHoldingTooMuchTogetherAreRefused) {
    const auto le = [](size_t value, int bytes) {
        std::string out;
        for (int i = 0; i < bytes; ++i) out += char(value >> (8 * i));
        return out;
    };
    constexpr size_t kPacked = size_t{1} << 20, kSize = size_t{1} << 30;
    const std::string name = "a.bin";
    const std::string sizes = le(0, 4) + le(kPacked, 4) + le(kSize, 4) + le(name.size(), 2) + le(0, 2);
    std::string zip = std::string("PK\x03\x04", 4) + le(20, 2) + le(0, 2) + le(8, 2) + le(0, 4) + sizes + name;
    zip.append(kPacked, '\0');
    const size_t directory = zip.size();
    constexpr size_t kEntries = 3;
    const std::string entry = std::string("PK\x01\x02", 4) + le(20, 2) + le(20, 2) + le(0, 2) + le(8, 2) + le(0, 4) + sizes +
                              std::string(14, char(0)) + name;
    for (size_t i = 0; i < kEntries; ++i) zip += entry;
    zip += std::string("PK\x05\x06", 4) + le(0, 4) + le(kEntries, 2) + le(kEntries, 2) + le(zip.size() - directory, 4) +
           le(directory, 4) + le(0, 2);
    EXPECT_THROW(listZip(zip), std::runtime_error);
}

// scan-bench builds a library in its --data folder: it empties only a folder that is missing, empty or one it made,
// and never one that is, or holds, the player's own data.
TEST(ScanBench, EmptiesOnlyAFolderItMade) {
    namespace fs = std::filesystem;
    const auto root = testutil::tempDir() / "scan-bench-data";
    fs::remove_all(root);
    const auto write = [](const fs::path& file) {
        fs::create_directories(file.parent_path());
        std::ofstream(file) << "x";
    };
    const auto notes = root / "notes";
    write(notes / "keep.txt");
    EXPECT_TRUE(camelcli::clearBenchData(notes, {}));
    EXPECT_TRUE(fs::exists(notes / "keep.txt")) << "a folder of the user's is not emptied";
    const auto player = root / "Local" / "CamelPlayer";
    write(player / "settings.json");
    EXPECT_TRUE(camelcli::clearBenchData(player, {player}));
    EXPECT_TRUE(camelcli::clearBenchData(root / "Local", {player}));
    EXPECT_TRUE(fs::exists(player / "settings.json")) << "the player's data is never emptied";
    const auto bench = root / "bench";
    EXPECT_FALSE(camelcli::clearBenchData(bench, {player})) << "a missing folder is made";
    write(bench / "library.db");
    EXPECT_FALSE(camelcli::clearBenchData(bench, {player})) << "one scan-bench made is emptied again";
    EXPECT_FALSE(fs::exists(bench / "library.db"));
    fs::remove_all(root);
}

bool waitUntil(const std::function<bool()>& condition) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (!condition()) {
        if (std::chrono::steady_clock::now() > until) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return true;
}

TEST(CrashDump, UnansweredPingWritesOneHangDump) {
    const auto directory = testutil::tempDir() / "hangdump-unit-test";
    std::filesystem::remove_all(directory);
    installCrashDumps(directory);
    std::vector<std::function<void()>> pings;
    std::mutex mutex;
    {
        HangWatch watch(
            [&](std::function<void()> ping) {
                std::lock_guard lock(mutex);
                pings.push_back(std::move(ping));
                return true;
            },
            std::chrono::seconds(2));
        EXPECT_TRUE(waitUntil([&] { return !dumpNames(directory).empty(); }));
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    }
    EXPECT_EQ(pings.size(), 1u);
    const auto names = dumpNames(directory);
    ASSERT_EQ(names.size(), 1u);
    EXPECT_TRUE(names.front().ends_with(L"-hang.dmp"));
    std::filesystem::remove_all(directory);
}

// A dump is written from a copy of the process made for it, which ends with the dump: none is left running, holding a
// copy of the whole process's memory.
#if defined(_WIN32)
TEST(CrashDump, AHangDumpLeavesNoCopyOfTheProcessRunning) {
    const auto children = [] {
        std::vector<DWORD> found;
        const HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof entry;
        for (BOOL more = Process32FirstW(list, &entry); more; more = Process32NextW(list, &entry))
            if (entry.th32ParentProcessID == GetCurrentProcessId()) found.push_back(entry.th32ProcessID);
        CloseHandle(list);
        return found;
    };
    const auto directory = testutil::tempDir() / "hangdump-copy";
    std::filesystem::remove_all(directory);
    installCrashDumps(directory);
    const auto before = children();
    {
        HangWatch watch([](const std::function<void()>&) { return true; }, std::chrono::seconds(1));
        EXPECT_TRUE(waitUntil([&] { return !dumpNames(directory).empty(); }));
    }
    ASSERT_EQ(dumpNames(directory).size(), 1u);
    auto after = children();
    std::erase_if(after, [&](DWORD id) { return std::ranges::find(before, id) != before.end(); });
    EXPECT_TRUE(after.empty()) << after.size() << " processes left, the first " << after.front();
    for (const DWORD id : after)
        if (const HANDLE left = OpenProcess(PROCESS_TERMINATE, FALSE, id)) {
            TerminateProcess(left, 1);
            CloseHandle(left);
        }
    std::filesystem::remove_all(directory);
}
#endif

// A long session whose UI stops answering again and again keeps no more dumps than a start leaves.
TEST(CrashDump, AHangDumpKeepsTheLimitDuringASession) {
    const auto directory = testutil::tempDir() / "hangdump-limit";
    std::filesystem::remove_all(directory);
    installCrashDumps(directory);
    for (size_t i = 0; i < kKeptCrashDumps; ++i)
        std::ofstream(directory / ("crash-20200101-00000" + std::to_string(i) + "-hang.dmp")) << std::string(64, 'd');
    std::vector<std::function<void()>> pings;
    std::mutex mutex;
    {
        HangWatch watch(
            [&](std::function<void()> ping) {
                std::lock_guard lock(mutex);
                pings.push_back(std::move(ping));
                return true;
            },
            std::chrono::seconds(1));
        EXPECT_TRUE(waitUntil([&] {
            return std::ranges::any_of(dumpNames(directory),
                                       [](const std::wstring& name) { return !name.starts_with(L"crash-2020"); });
        }));
    }
    auto names = dumpNames(directory);
    std::sort(names.begin(), names.end());
    EXPECT_EQ(names.size(), kKeptCrashDumps);
    EXPECT_FALSE(names.empty() || names.back().starts_with(L"crash-2020")) << "the new dump is kept";
    std::filesystem::remove_all(directory);
}

TEST(CrashDump, AnsweredPingsWriteNoDump) {
    const auto directory = testutil::tempDir() / "hangdump-answered";
    std::filesystem::remove_all(directory);
    installCrashDumps(directory);
    std::atomic<size_t> pings = 0;
    {
        HangWatch watch(
            [&](const std::function<void()>& ping) {
                ++pings;
                ping();
                return true;
            },
            std::chrono::seconds(2));
        EXPECT_TRUE(waitUntil([&] { return pings >= 4; }));
    }
    EXPECT_TRUE(dumpNames(directory).empty());
    std::filesystem::remove_all(directory);
}

TEST(CrashDump, NoDumpsOrAnUnusableDirectoryNeverBlockStartup) {
    const auto directory = testutil::tempDir() / "crashdump-empty";
    std::filesystem::remove_all(directory);
    EXPECT_NO_THROW(installCrashDumps(directory)); // created empty
    EXPECT_TRUE(std::filesystem::is_directory(directory));
    std::filesystem::remove_all(directory);
    const auto file = testutil::tempDir() / "crashdump-not-a-directory";
    std::ofstream(file) << "x";
    EXPECT_NO_THROW(installCrashDumps(file / "crashdumps")); // cannot be created under a file
    EXPECT_NO_THROW(pruneCrashDumps(file, kKeptCrashDumps));
    std::filesystem::remove(file);
}

} // namespace
