// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace camel::platform {

struct XmlNode {
    std::string name;
    std::string text;
    std::map<std::string, std::string> attributes;
    std::vector<XmlNode> children;

    const XmlNode* child(std::string_view childName) const {
        const auto found = std::ranges::find_if(children, [&](const XmlNode& node) { return node.name == childName; });
        return found == children.end() ? nullptr : &*found;
    }
    std::string childText(std::string_view childName) const {
        const XmlNode* node = child(childName);
        return node ? node->text : std::string();
    }
};

std::optional<XmlNode> parseXml(std::string_view xml);

} // namespace camel::platform
