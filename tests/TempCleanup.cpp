// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "TestUtil.h"

namespace {

// A test's own folder in testtmp carries its process's ID, as "<name>-<pid>-<time>", so every run made new ones. They go
// once the run has passed, this process's alone, as another run may share testtmp; a failed run keeps them to look into.
class TempCleanup : public ::testing::Environment {
public:
    // The tests are chosen by now, and a child a test starts to run one test would leave it to another shard.
    void SetUp() override {
        testutil::tempDir();
        for (const char* name : {"GTEST_TOTAL_SHARDS", "GTEST_SHARD_INDEX"})
#if defined(_WIN32)
            _putenv_s(name, "");
#else
            unsetenv(name);
#endif
    }
    void TearDown() override {
        if (::testing::UnitTest::GetInstance()->Failed()) return;
        const auto mark = "-" + std::to_string(camel::platform::processId()) + "-";
        std::vector<std::filesystem::path> own;
        std::error_code error;
        for (std::filesystem::recursive_directory_iterator it(testutil::tempDir(), error), end; !error && it != end;
             it.increment(error)) {
            if (it->path().filename().string().find(mark) != std::string::npos) {
                own.push_back(it->path());
                it.disable_recursion_pending();
            } else if (it.depth() >= 1) {
                it.disable_recursion_pending();
            }
        }
        for (const auto& path : own) std::filesystem::remove_all(path, error);
    }
};

[[maybe_unused]] const auto* const registered = ::testing::AddGlobalTestEnvironment(new TempCleanup);

} // namespace
