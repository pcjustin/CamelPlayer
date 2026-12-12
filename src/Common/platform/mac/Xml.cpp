// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Xml.h"

#include <libxml/xmlreader.h>

#include <memory>
#include <utility>

namespace camel::platform {

namespace {

constexpr size_t kDeepestNesting = 64;

std::string textOf(const xmlChar* value) {
    return value ? reinterpret_cast<const char*>(value) : "";
}

} // namespace

std::optional<XmlNode> parseXml(std::string_view xml) {
    const std::unique_ptr<xmlTextReader, decltype(&xmlFreeTextReader)> reader(
        xmlReaderForMemory(xml.data(), int(xml.size()), nullptr, nullptr,
                           XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING),
        xmlFreeTextReader);
    if (!reader) return std::nullopt;
    XmlNode root;
    std::vector<XmlNode*> open{&root};
    int result = 0;
    while ((result = xmlTextReaderRead(reader.get())) == 1) {
        const int type = xmlTextReaderNodeType(reader.get());
        if (type == XML_READER_TYPE_DOCUMENT_TYPE) return std::nullopt;
        if (type == XML_READER_TYPE_ELEMENT) {
            if (open.size() > kDeepestNesting) return std::nullopt;
            XmlNode node;
            node.name = textOf(xmlTextReaderConstLocalName(reader.get()));
            const bool empty = xmlTextReaderIsEmptyElement(reader.get()) == 1;
            for (int more = xmlTextReaderMoveToFirstAttribute(reader.get()); more == 1;
                 more = xmlTextReaderMoveToNextAttribute(reader.get()))
                node.attributes[textOf(xmlTextReaderConstLocalName(reader.get()))] =
                    textOf(xmlTextReaderConstValue(reader.get()));
            open.back()->children.push_back(std::move(node));
            if (!empty) open.push_back(&open.back()->children.back());
        } else if (type == XML_READER_TYPE_END_ELEMENT) {
            if (open.size() <= 1) return std::nullopt;
            open.pop_back();
        } else if (type == XML_READER_TYPE_TEXT || type == XML_READER_TYPE_CDATA) {
            open.back()->text += textOf(xmlTextReaderConstValue(reader.get()));
        }
    }
    if (result != 0 || root.children.empty()) return std::nullopt;
    return std::move(root.children.front());
}

} // namespace camel::platform
