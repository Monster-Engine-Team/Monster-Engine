#pragma once
/**
 * Templates.h - what a new project starts from: a folder in templates/ with
 *
 *   template.json   name, about, order, assets (files of the engine's to copy)
 *   files/          copied into the project
 *   preview.png     its picture
 *
 * templates/common goes into every project. "@PROJECT@" in a text file becomes the project's name.
 */
#include <filesystem>
#include <string>
#include <vector>

namespace mst {

struct Template {
    std::filesystem::path    folder;
    std::string              name, about;
    int                      order = 0;
    std::vector<std::string> assets;

    std::filesystem::path Preview() const {
        return folder / "preview.png";
    }
};

std::vector<Template> LoadTemplates();

// Empty when the name can be used.
std::string WrongName(const std::string& name);

// Makes the folder `location`/`name`. Fails if it is there already and not empty.
bool CreateProject(const Template& from, const std::string& name,
                   const std::filesystem::path& location, std::filesystem::path& made,
                   std::string* error);

}  // namespace mst
