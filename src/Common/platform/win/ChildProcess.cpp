// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/ChildProcess.h"

#include <windows.h>

#include <utility>
#include <vector>

#include "Common/platform/win/WideText.h"

namespace camel::platform {

namespace {

constexpr DWORD kEndLimitMs = 5000;

struct OutputPipe {
    HANDLE read = nullptr, write = nullptr;
};

std::optional<OutputPipe> pipeWhoseWriteEndIsInherited() {
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    OutputPipe pipe;
    if (!CreatePipe(&pipe.read, &pipe.write, &inherit, 0)) return std::nullopt;
    SetHandleInformation(pipe.read, HANDLE_FLAG_INHERIT, 0);
    return pipe;
}

struct CreatedProcess {
    PROCESS_INFORMATION process{};
    bool created = false;
    DWORD error = 0;
};

CreatedProcess createSuspendedInheritingOnly(HANDLE output, std::wstring command) {
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdOutput = output;
    startup.StartupInfo.hStdError = output;
    SIZE_T listSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &listSize);
    std::vector<char> list(listSize);
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list.data());
    const bool initialized = InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &listSize) != FALSE;
    const bool listed =
        initialized && UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                                 static_cast<void*>(&output), sizeof(output), nullptr, nullptr) != FALSE;
    CreatedProcess result;
    result.created = listed && CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
                                              CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                                              nullptr, &startup.StartupInfo, &result.process) != FALSE;
    result.error = GetLastError();
    if (initialized) DeleteProcThreadAttributeList(startup.lpAttributeList);
    return result;
}

HANDLE jobThatEndsWithThisProcess(HANDLE process) {
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) return nullptr;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    AssignProcessToJobObject(job, process);
    return job;
}

} // namespace

std::optional<SystemError> startProgram(const std::filesystem::path& program, const std::string& commandLine,
                                        const std::filesystem::path& workingFolder) {
    std::wstring command = toWide(commandLine);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, workingFolder.c_str(), &startup,
                        &process))
        return GetLastError();
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return std::nullopt;
}

std::optional<FinishedProgram> runForItsOutput(const std::string& commandLine) {
    const auto pipe = pipeWhoseWriteEndIsInherited();
    if (!pipe) return std::nullopt;
    std::wstring command = toWide(commandLine);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = pipe->write;
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION process{};
    const bool created =
        CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &process) != FALSE;
    CloseHandle(pipe->write);
    if (!created) {
        CloseHandle(pipe->read);
        return std::nullopt;
    }
    FinishedProgram finished;
    char chunk[4096];
    DWORD got = 0;
    while (ReadFile(pipe->read, chunk, sizeof(chunk), &got, nullptr) && got) finished.output.append(chunk, got);
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(process.hProcess, &code);
    finished.exitCode = code;
    CloseHandle(process.hProcess);
    CloseHandle(process.hThread);
    CloseHandle(pipe->read);
    return finished;
}

struct HelperProcess::Handles {
    HANDLE process = nullptr, job = nullptr, output = nullptr;
};

HelperProcess::Start HelperProcess::start(const std::string& commandLine) {
    const auto pipe = pipeWhoseWriteEndIsInherited();
    if (!pipe) return {};
    const auto child = createSuspendedInheritingOnly(pipe->write, toWide(commandLine));
    CloseHandle(pipe->write);
    if (!child.created) {
        CloseHandle(pipe->read);
        return {nullptr, true, child.error};
    }
    auto handles =
        std::make_unique<Handles>(child.process.hProcess, jobThatEndsWithThisProcess(child.process.hProcess), pipe->read);
    ResumeThread(child.process.hThread);
    CloseHandle(child.process.hThread);
    return {std::unique_ptr<HelperProcess>(new HelperProcess(std::move(handles))), true, 0};
}

HelperProcess::HelperProcess(std::unique_ptr<Handles> handles) : handles_(std::move(handles)) {}

HelperProcess::~HelperProcess() {
    end();
    CloseHandle(handles_->output);
}

bool HelperProcess::ended() const {
    return !handles_->process || WaitForSingleObject(handles_->process, 0) == WAIT_OBJECT_0;
}

size_t HelperProcess::waitForOutput(char* buffer, size_t size) {
    DWORD got = 0;
    return ReadFile(handles_->output, buffer, DWORD(size), &got, nullptr) ? got : 0;
}

void HelperProcess::end() {
    if (HANDLE process = std::exchange(handles_->process, nullptr)) {
        TerminateProcess(process, 0);
        WaitForSingleObject(process, kEndLimitMs);
        CloseHandle(process);
    }
    if (HANDLE job = std::exchange(handles_->job, nullptr)) CloseHandle(job);
}

} // namespace camel::platform
