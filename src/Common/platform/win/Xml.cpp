// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Xml.h"

#include <windows.h>
#include <objbase.h>
#include <shlwapi.h>
#include <wrl/client.h>
#include <xmllite.h>

#include <utility>

#include "Common/platform/win/WideText.h"

#pragma comment(lib, "xmllite.lib")
#pragma comment(lib, "shlwapi.lib")

namespace camel::platform {

namespace {

using Microsoft::WRL::ComPtr;

constexpr size_t kDeepestNesting = 64;

} // namespace

std::optional<XmlNode> parseXml(std::string_view xml) {
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(xml.data()), UINT(xml.size())));
    ComPtr<IXmlReader> reader;
    if (!stream || FAILED(CreateXmlReader(IID_PPV_ARGS(&reader), nullptr)) || FAILED(reader->SetInput(stream.Get())))
        return std::nullopt;
    XmlNode root;
    std::vector<XmlNode*> open{&root};
    XmlNodeType type{};
    HRESULT result = S_OK;
    while ((result = reader->Read(&type)) == S_OK) {
        const wchar_t* value = nullptr;
        if (type == XmlNodeType_Element) {
            if (open.size() > kDeepestNesting) return std::nullopt;
            XmlNode node;
            if (FAILED(reader->GetLocalName(&value, nullptr))) return std::nullopt;
            node.name = toUtf8(value);
            const bool empty = reader->IsEmptyElement() != FALSE;
            for (HRESULT more = reader->MoveToFirstAttribute(); more == S_OK; more = reader->MoveToNextAttribute()) {
                const wchar_t* name = nullptr;
                if (FAILED(reader->GetLocalName(&name, nullptr)) || FAILED(reader->GetValue(&value, nullptr)))
                    return std::nullopt;
                node.attributes[toUtf8(name)] = toUtf8(value);
            }
            open.back()->children.push_back(std::move(node));
            if (!empty) open.push_back(&open.back()->children.back());
        } else if (type == XmlNodeType_EndElement) {
            if (open.size() <= 1) return std::nullopt;
            open.pop_back();
        } else if (type == XmlNodeType_Text || type == XmlNodeType_CDATA) {
            if (FAILED(reader->GetValue(&value, nullptr))) return std::nullopt;
            open.back()->text += toUtf8(value);
        }
    }
    if (FAILED(result) || root.children.empty()) return std::nullopt;
    return std::move(root.children.front());
}

} // namespace camel::platform
