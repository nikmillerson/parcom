#include "xml_parser.h"
#include <memory>
#include <stdexcept>

XMLParser::XMLParser() { xmlInitParser(); }
XMLParser::~XMLParser() { xmlCleanupParser(); }

std::vector<TargetInfo> XMLParser::parseFile(const std::string& filename) {
    std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)> doc(
        xmlReadFile(filename.c_str(), nullptr, XML_PARSE_NONET), xmlFreeDoc);
    if (!doc) throw std::runtime_error("Не удалось разобрать XML: " + filename);
    if (doc->intSubset || doc->extSubset) throw std::runtime_error("DTD в файле целей не поддерживается");
    auto* root = xmlDocGetRootElement(doc.get());
    if (!root || !xmlStrEqual(root->name, BAD_CAST "targets"))
        throw std::runtime_error("Корневой элемент XML должен быть targets");
    std::vector<TargetInfo> targets;
    for (auto* node = root->children; node; node = node->next) {
        if (node->type != XML_ELEMENT_NODE || !xmlStrEqual(node->name, BAD_CAST "target")) continue;
        TargetInfo target{getNodeContent(node, "url"), getNodeContent(node, "data")};
        if (target.url.rfind("http://", 0) != 0 && target.url.rfind("https://", 0) != 0)
            throw std::runtime_error("Цель должна содержать URL http:// или https://");
        if (target.url.size() > 65536 || target.data.size() > 65536 || targets.size() >= 100000)
            throw std::runtime_error("Превышен размер файла целей");
        targets.push_back(std::move(target));
    }
    return targets;
}

std::string XMLParser::getNodeContent(xmlNode* node, const std::string& name) {
    for (auto* cur = node->children; cur; cur = cur->next) {
        if (cur->type != XML_ELEMENT_NODE || !xmlStrEqual(cur->name, BAD_CAST name.c_str())) continue;
        xmlChar* text = xmlNodeGetContent(cur);
        if (!text) return {};
        std::string result(reinterpret_cast<char*>(text));
        xmlFree(text);
        return result;
    }
    return {};
}
