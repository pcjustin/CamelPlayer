// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "TestUtil.h"

class PlatformTestFolder : public ::testing::Test {
protected:
    PlatformTestFolder() {
        const auto* test = ::testing::UnitTest::GetInstance()->current_test_info();
        folder_ = testutil::tempDir() / (std::string(test->test_suite_name()) + "-" + test->name());
        remove();
        std::filesystem::create_directories(folder_);
    }
    ~PlatformTestFolder() override { remove(); }

    const std::filesystem::path& folder() const { return folder_; }

    static void write(const std::filesystem::path& file, const std::string& text) {
        std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
    }
    static std::string read(const std::filesystem::path& file) {
        std::ifstream in(file, std::ios::binary);
        return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    }
    static bool makeJunction(const std::filesystem::path& link, const std::filesystem::path& target) {
        const auto command = L"cmd /c mklink /J \"" + link.wstring() + L"\" \"" + target.wstring() + L"\" >nul";
        return _wsystem(command.c_str()) == 0;
    }

private:
    void remove() const {
        std::error_code error;
        std::filesystem::remove_all(LR"(\\?\)" + folder_.wstring(), error);
    }

    std::filesystem::path folder_;
};
