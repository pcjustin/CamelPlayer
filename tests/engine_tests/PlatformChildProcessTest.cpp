// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

#include "Common/platform/ChildProcess.h"
#include "Common/platform/Environment.h"
#include "Common/platform/Paths.h"
#include "TestUtil.h"

namespace fs = std::filesystem;
namespace platform = camel::platform;
using Clock = std::chrono::steady_clock;

namespace {

#if defined(_WIN32)
fs::path shell() {
    return platform::environmentPath("ComSpec");
}

std::string shellCommand(const std::string& script) {
    return "\"" + camel::utf8Of(shell()) + "\" /d /c " + script;
}
#else
fs::path shell() {
    return "/bin/sh";
}

std::string shellCommand(const std::string& script) {
    return "/bin/sh -c " + script;
}
#endif

std::string allOutput(platform::HelperProcess& process) {
    std::string output;
    char buffer[256];
    while (const size_t size = process.waitForOutput(buffer, sizeof(buffer))) output.append(buffer, size);
    return output;
}

bool within(std::chrono::seconds limit, const auto& condition) {
    for (const auto end = Clock::now() + limit; Clock::now() < end; std::this_thread::sleep_for(std::chrono::milliseconds(20)))
        if (condition()) return true;
    return condition();
}

} // namespace

TEST(PlatformChildProcess, AFinishedProgramGivesItsOutputAndExitCode) {
#if defined(_WIN32)
    const auto finished = platform::runForItsOutput(shellCommand("\"echo one&echo two&exit 7\""));
    ASSERT_TRUE(finished);
    EXPECT_EQ(finished->output, "one\r\ntwo\r\n");
#else
    const auto finished = platform::runForItsOutput(shellCommand("\"echo one;echo two;exit 7\""));
    ASSERT_TRUE(finished);
    EXPECT_EQ(finished->output, "one\ntwo\n");
#endif
    EXPECT_EQ(finished->exitCode, 7u);
}

TEST(PlatformChildProcess, AMissingProgramIsNotRun) {
    EXPECT_FALSE(platform::runForItsOutput("\"C:\\camelplayer-no-such-program.exe\""));
    EXPECT_TRUE(platform::startProgram("C:\\camelplayer-no-such-program.exe", "x", testutil::tempDir()));
    const auto started = platform::HelperProcess::start(R"("C:\camelplayer-no-such-program.exe")");
    EXPECT_FALSE(started.process);
    EXPECT_TRUE(started.hasOutputPipe);
    EXPECT_NE(started.error, 0u);
}

TEST(PlatformChildProcess, AStartedProgramRunsInItsWorkingFolder) {
    const auto folder = testutil::tempDir() / fs::path(L"platform child \u97F3");
    fs::remove_all(folder);
    fs::create_directories(folder);
#if defined(_WIN32)
    ASSERT_FALSE(platform::startProgram(shell(), shellCommand("\"echo here>started.tmp&ren started.tmp started.txt\""), folder));
#else
    ASSERT_FALSE(platform::startProgram(shell(), shellCommand("\"echo here>started.tmp;mv started.tmp started.txt\""), folder));
#endif
    EXPECT_TRUE(within(std::chrono::seconds(20), [&] { return fs::exists(folder / "started.txt"); }));
}

TEST(PlatformChildProcess, AHelpersOutputAndErrorsAreReadToTheirEnd) {
#if defined(_WIN32)
    const auto started = platform::HelperProcess::start(shellCommand("\"echo out&echo err>&2\""));
    ASSERT_TRUE(started.process);
    EXPECT_EQ(allOutput(*started.process), "out\r\nerr\r\n");
#else
    const auto started = platform::HelperProcess::start(shellCommand("\"echo out;echo err>&2\""));
    ASSERT_TRUE(started.process);
    EXPECT_EQ(allOutput(*started.process), "out\nerr\n");
#endif
    EXPECT_TRUE(within(std::chrono::seconds(20), [&] { return started.process->ended(); }));
}

TEST(PlatformChildProcess, EndingAHelperEndsItsChildrenAndItsOutput) {
#if defined(_WIN32)
    const auto started = platform::HelperProcess::start(shellCommand("\"echo ready&ping -n 60 127.0.0.1\""));
#else
    const auto started = platform::HelperProcess::start(shellCommand("\"echo ready;sleep 60\""));
#endif
    ASSERT_TRUE(started.process);
    char buffer[256];
    ASSERT_GT(started.process->waitForOutput(buffer, sizeof(buffer)), 0u);
    EXPECT_FALSE(started.process->ended());
    const auto before = Clock::now();
    started.process->end();
    EXPECT_TRUE(started.process->ended());
    allOutput(*started.process);
    EXPECT_LT(Clock::now() - before, std::chrono::seconds(20));
    started.process->end();
}

#if !defined(_WIN32)
TEST(PlatformChildProcess, EndingAHelperEndsAChildItIsJustStarting) {
    for (int run = 0; run < 400; ++run) {
        const auto started = platform::HelperProcess::start(shellCommand("\"echo ready;sleep 5;true\""));
        ASSERT_TRUE(started.process);
        char buffer[256];
        ASSERT_GT(started.process->waitForOutput(buffer, sizeof(buffer)), 0u);
        std::this_thread::sleep_for(std::chrono::microseconds(run * 37 % 1500));
        const auto before = Clock::now();
        started.process->end();
        allOutput(*started.process);
        ASSERT_LT(Clock::now() - before, std::chrono::seconds(4)) << "run " << run;
    }
}

TEST(PlatformChildProcess, AHelperEndsWithAProgramThatIsKilled) {
    int ends[2];
    ASSERT_EQ(pipe(ends), 0);
    const pid_t program = fork();
    if (program == 0) {
        const auto started = platform::HelperProcess::start(shellCommand("\"echo $$;exec sleep 60\""));
        char line[32];
        const size_t size = started.process ? started.process->waitForOutput(line, sizeof(line)) : 0;
        const bool written = write(ends[1], line, size) == ssize_t(size);
        kill(getpid(), written ? SIGKILL : SIGTERM);
    }
    close(ends[1]);
    char line[32]{};
    ASSERT_GT(read(ends[0], line, sizeof(line) - 1), 0);
    close(ends[0]);
    waitpid(program, nullptr, 0);
    const pid_t helper = std::stoi(line);
    ASSERT_GT(helper, 1);
    const bool ended = within(std::chrono::seconds(5), [&] { return kill(helper, 0) != 0; });
    if (!ended) kill(helper, SIGKILL);
    EXPECT_TRUE(ended);
}
#endif
