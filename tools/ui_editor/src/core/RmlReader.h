#pragma once
/**
 * RmlReader.h - the text of a .rml file into widgets, losing nothing: a file that cannot be read
 * whole is refused, since saving it would drop the rest.
 */
#include <string>

#include "UIWidgetTree.h"

namespace ued {

struct RmlParts {
    std::string             head;  // up to <body>
    se::Scope<UIWidgetNode> body;
    std::string             tail;  // after </body>
};

bool ReadRmlFile(const std::string& rml, RmlParts& parts, std::string* error);

}  // namespace ued
