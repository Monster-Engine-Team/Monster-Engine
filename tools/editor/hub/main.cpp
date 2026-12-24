#include <cstring>
#include <filesystem>
#include <iostream>

#include "HubLayer.h"
#include "Platform.h"
#include "ProjectList.h"
#include "Templates.h"
#include "engine/Application.h"
#include "engine/Log.h"

namespace {

// monster_hub --new <name> [--template <name>] [--in <folder>]: without a window.
int NewProject(int argc, char** argv) {
    namespace fs = std::filesystem;
    std::string name, from = "Empty";
    auto        list     = mst::ProjectList::Load();
    fs::path    location = list.location;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string option = argv[i];
        if (option == "--new") name = mst::ToUtf8(argv[i + 1]);
        if (option == "--template") from = mst::ToUtf8(argv[i + 1]);
        if (option == "--in") location = argv[i + 1];
    }
    if (location.empty()) location = mst::DocumentsFolder() / "Monster Projects";
    const auto           templates = mst::LoadTemplates();
    std::string          error     = mst::WrongName(name), names;
    const mst::Template* chosen    = nullptr;
    for (const auto& one : templates) {
        if (one.name == from) chosen = &one;
        names += (names.empty() ? "" : ", ") + one.name;
    }
    if (error.empty() && !chosen) error = "There is no template '" + from + "'; there are " + names;
    fs::path made;
    if (!error.empty() || !mst::CreateProject(*chosen, name, location, made, &error)) {
        std::cout << error << std::endl;
        return 1;
    }
    list.Opened(made);
    list.Save();
    std::cout << "Project: " << mst::ToUtf8(made) << std::endl;
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    // The assets and templates are the ones beside the program, also when it is started from a
    // folder that has assets of its own, such as the repository's.
    namespace fs = std::filesystem;
    std::error_code ec;
    for (const fs::path& folder : {mst::ProgramFolder(), mst::ProgramFolder().parent_path()}) {
        if (!fs::exists(folder / "templates", ec)) continue;
        fs::current_path(folder, ec);
        break;
    }
    if (argc > 1 && std::strcmp(argv[1], "--new") == 0) {
        se::LogInit(false);
        return NewProject(argc, argv);
    }

    mst::CloseOwnConsole();

    se::ApplicationSpecification spec;
    spec.Name            = "Monster Hub";
    spec.WindowWidth     = 1120;
    spec.WindowHeight    = 720;
    spec.WindowDecorated = true;
    spec.StartMaximized  = false;
    spec.EnableImGui     = true;
    spec.CloseOnEscape   = false;
    se::Application app(spec);
    app.PushLayer<mst::HubLayer>();
    return app.Run();
}
