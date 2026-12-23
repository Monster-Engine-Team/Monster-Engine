#pragma once
/**
 * ToolList.h - the tools that monster_mcp offers, as MCP clients read them.
 */
#include <string>
#include <vector>

namespace mst {

struct ToolInfo {
    const char* name;
    const char* title;
    const char* about;
    const char* arguments;            // the properties of a JSON schema
    const char* required    = "";     // their names, with commas
    bool        reads       = false;  // changes nothing
    bool        destructive = false;  // may lose something that cannot be had back
};

const std::vector<ToolInfo>& Tools();

// What a client should know before it starts.
extern const char* const kInstructions;

}  // namespace mst
