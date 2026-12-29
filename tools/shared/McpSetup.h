#pragma once
/**
 * McpSetup.h - what to put in an MCP client's configuration for it to find monster_mcp.
 */
#include <filesystem>
#include <string>

namespace mst {

// JSON. With a project, the client works in that one; without, it chooses.
std::string McpSetup(const std::filesystem::path& project = {});

}  // namespace mst
