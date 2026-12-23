// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/ChildProcess.h"

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

extern char** environ; // NOLINT

namespace camel::platform {

namespace {

// Splits a command line as CreateProcess and the Microsoft C runtime do: the program up to a space or between quotes,
// then arguments where quotes group, "" inside quotes is a quote, and backslashes escape only before a quote.
std::vector<std::string> argumentsOf(std::string_view line) {
    std::vector<std::string> arguments;
    size_t at = line.find_first_not_of(" \t");
    if (at == std::string_view::npos) return arguments;
    const bool quotedProgram = line[at] == '"';
    const size_t programEnd = quotedProgram ? line.find('"', at + 1) : line.find_first_of(" \t", at);
    arguments.emplace_back(line.substr(at + quotedProgram, programEnd - at - quotedProgram));
    at = programEnd == std::string_view::npos ? line.size() : programEnd + quotedProgram;
    for (;;) {
        at = line.find_first_not_of(" \t", at);
        if (at == std::string_view::npos) return arguments;
        std::string argument;
        bool quoted = false;
        size_t backslashes = 0;
        for (; at < line.size(); ++at) {
            const char c = line[at];
            if (c == '\\') {
                ++backslashes;
                continue;
            }
            if (c == '"') {
                argument.append(backslashes / 2, '\\');
                if (backslashes % 2 == 1)
                    argument += '"';
                else if (quoted && at + 1 < line.size() && line[at + 1] == '"')
                    argument += line[++at];
                else
                    quoted = !quoted;
                backslashes = 0;
                continue;
            }
            argument.append(std::exchange(backslashes, 0), '\\');
            if (!quoted && (c == ' ' || c == '\t')) break;
            argument += c;
        }
        argument.append(backslashes, '\\');
        arguments.push_back(std::move(argument));
    }
}

struct Spawned {
    pid_t pid = -1;
    int error = 0;
};

constexpr pid_t kThisGroup = -1, kOwnGroup = 0;

// Only standard input, output and error reach the child, as Windows passes only the handles it lists.
Spawned spawn(const char* program, const std::string& commandLine, int output, int errors, pid_t group,
              const char* folder = nullptr, int input = -1) {
    const std::vector<std::string> arguments = argumentsOf(commandLine);
    if (arguments.empty()) return {-1, ENOENT};
    std::vector<char*> argv;
    for (const std::string& argument : arguments) argv.push_back(const_cast<char*>(argument.c_str()));
    argv.push_back(nullptr);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (input >= 0)
        posix_spawn_file_actions_adddup2(&actions, input, STDIN_FILENO);
    else
        posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    if (output >= 0)
        posix_spawn_file_actions_adddup2(&actions, output, STDOUT_FILENO);
    else
        posix_spawn_file_actions_addinherit_np(&actions, STDOUT_FILENO);
    if (errors >= 0)
        posix_spawn_file_actions_adddup2(&actions, errors, STDERR_FILENO);
    else
        posix_spawn_file_actions_addinherit_np(&actions, STDERR_FILENO);
    if (folder) posix_spawn_file_actions_addchdir_np(&actions, folder);
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setflags(&attributes, short(POSIX_SPAWN_CLOEXEC_DEFAULT | (group >= 0 ? POSIX_SPAWN_SETPGROUP : 0)));
    if (group >= 0) posix_spawnattr_setpgroup(&attributes, group);
    Spawned spawned;
    spawned.error = program ? posix_spawn(&spawned.pid, program, &actions, &attributes, argv.data(), environ)
                            : posix_spawnp(&spawned.pid, argv[0], &actions, &attributes, argv.data(), environ);
    if (spawned.error != 0) spawned.pid = -1;
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    return spawned;
}

struct OutputPipe {
    int read = -1, write = -1;
};

std::optional<OutputPipe> outputPipe() {
    int ends[2];
    if (pipe(ends) != 0) return std::nullopt;
    fcntl(ends[0], F_SETFD, FD_CLOEXEC);
    fcntl(ends[1], F_SETFD, FD_CLOEXEC);
    return OutputPipe{ends[0], ends[1]};
}

size_t readSome(int fd, char* buffer, size_t size) {
    ssize_t got = 0;
    do got = read(fd, buffer, size);
    while (got < 0 && errno == EINTR);
    return got > 0 ? size_t(got) : 0;
}

} // namespace

std::optional<SystemError> startProgram(const std::filesystem::path& program, const std::string& commandLine,
                                        const std::filesystem::path& workingFolder) {
    const Spawned child = spawn(program.c_str(), commandLine, -1, -1, kThisGroup, workingFolder.c_str());
    if (child.pid < 0) return SystemError(child.error);
    std::thread([pid = child.pid] { waitpid(pid, nullptr, 0); }).detach();
    return std::nullopt;
}

std::optional<FinishedProgram> runForItsOutput(const std::string& commandLine) {
    const auto pipe = outputPipe();
    if (!pipe) return std::nullopt;
    const Spawned child = spawn(nullptr, commandLine, pipe->write, -1, kThisGroup);
    close(pipe->write);
    if (child.pid < 0) {
        close(pipe->read);
        return std::nullopt;
    }
    FinishedProgram finished;
    char chunk[4096];
    while (const size_t got = readSome(pipe->read, chunk, sizeof(chunk))) finished.output.append(chunk, got);
    close(pipe->read);
    int status = 0;
    while (waitpid(child.pid, &status, 0) < 0 && errno == EINTR) {
    }
    finished.exitCode = WIFEXITED(status) ? uint32_t(WEXITSTATUS(status)) : uint32_t(128 + WTERMSIG(status));
    return finished;
}

struct HelperProcess::Handles {
    pid_t process = -1;
    int output = -1;
    pid_t watcher = -1; // ends the group once `alive`, closed with this process however it ends, reads as closed
    int alive = -1;
    bool reaped = false, killed = false;
};

// The helper leads its own process group, so that end() takes its children with it as Windows' job object does.
HelperProcess::Start HelperProcess::start(const std::string& commandLine) {
    const auto pipe = outputPipe();
    if (!pipe) return {};
    const Spawned child = spawn(nullptr, commandLine, pipe->write, pipe->write, kOwnGroup);
    close(pipe->write);
    if (child.pid < 0) {
        close(pipe->read);
        return {nullptr, true, SystemError(child.error)};
    }
    auto handles = std::make_unique<Handles>(Handles{child.pid, pipe->read});
    if (const auto alive = outputPipe()) {
        const auto* const watch = R"(/bin/sh -c "exec >/dev/null 2>&1; read -r _; kill -KILL 0")";
        handles->watcher = spawn(nullptr, watch, -1, -1, child.pid, nullptr, alive->read).pid;
        handles->alive = alive->write;
        close(alive->read);
    }
    return {std::unique_ptr<HelperProcess>(new HelperProcess(std::move(handles))), true, 0};
}

HelperProcess::HelperProcess(std::unique_ptr<Handles> handles) : handles_(std::move(handles)) {}

HelperProcess::~HelperProcess() {
    end();
    close(handles_->output);
    if (handles_->alive >= 0) close(handles_->alive);
}

bool HelperProcess::ended() const {
    if (!handles_->reaped && waitpid(handles_->process, nullptr, WNOHANG) == handles_->process) handles_->reaped = true;
    return handles_->reaped;
}

size_t HelperProcess::waitForOutput(char* buffer, size_t size) {
    return readSome(handles_->output, buffer, size);
}

void HelperProcess::end() {
    if (std::exchange(handles_->killed, true)) return;
    kill(-handles_->process, SIGKILL);
    const auto reap = [](pid_t process) {
        while (waitpid(process, nullptr, 0) < 0 && errno == EINTR) {
        }
    };
    if (!std::exchange(handles_->reaped, true)) reap(handles_->process);
    if (handles_->watcher > 0) reap(handles_->watcher);
}

} // namespace camel::platform
