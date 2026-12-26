#include <cstddef>
#include <cstdint>

#include "services/opml_document.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const QByteArray bytes(reinterpret_cast<const char*>(data), static_cast<qsizetype>(size));
    const tide::services::OpmlParseResult result = tide::services::parseOpml(bytes);
    if (result.ok()) tide::services::serializeOpml(result.document);
    return 0;
}
