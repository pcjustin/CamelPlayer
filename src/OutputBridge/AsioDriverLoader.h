// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once
#include <functional>
#include <memory>
#include <string>

#include "Common/settings/Settings.h"
#include "OutputBridge/IOutput.h"

namespace camel::audio {
namespace asio {
struct Driver;
}

using AsioDriverLoader = std::function<asio::Driver*(const std::string& savedClsid)>;

std::unique_ptr<IOutput> createAsioOutput(const AsioSettings& s, AsioDriverLoader loadDriver);

} // namespace camel::audio
