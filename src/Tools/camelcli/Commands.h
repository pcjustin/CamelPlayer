// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once
#include <optional>
#include <string>
#include <vector>

namespace camelcli {

using Args = std::vector<std::string>;

// Returns the value after `--name`, if present.
std::optional<std::string> option(const Args& args, const char* name);
bool flag(const Args& args, const char* name);
std::vector<std::string> positional(const Args& args);

int cmdDecode(const Args& args);
int cmdCompareDecoders(const Args& args);
int cmdListDevices(const Args& args);
int cmdPlay(const Args& args);
int cmdPlayQueue(const Args& args);
int cmdCapture(const Args& args);
int cmdGenTestAudio(const Args& args);
int cmdSplitFlac(const Args& args);
int cmdGenLibrary(const Args& args);
int cmdBenchOne(const Args& args);
int cmdBenchDecoders(const Args& args);
int cmdScanBench(const Args& args);
int cmdLoad(const Args& args);

} // namespace camelcli
