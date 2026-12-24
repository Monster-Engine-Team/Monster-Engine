#include <cstring>
#include <iostream>

#include "EditorLayer.h"
#include "Exporter.h"
#include "Platform.h"
#include "ProjectList.h"
#include "engine/Application.h"
#include "engine/core/Project.h"

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--export") == 0) return mst::ExportFromArgs(argc, argv);

    std::string error;
    if (!se::Project::OpenFromArgs(argc, argv, &error)) {
        mst::ShowError("Cannot open the project", error);
        return 1;
    }
    if (!se::Project::IsOpen()) {
        // Without a project there is nothing to edit: the hub is where one is chosen.
        if (mst::StartProgram(mst::ProgramFolder() / "monster_hub.exe", {}, &error)) return 0;
        std::cerr << "Give a project to open: monster_editor --project <folder>" << std::endl;
        return 1;
    }

    auto list = mst::ProjectList::Load();
    list.Opened(se::Project::Root());
    list.Save();

    se::ApplicationSpecification spec;
    spec.Name            = "monster_editor";
    spec.WindowWidth     = 1600;
    spec.WindowHeight    = 900;
    spec.WindowDecorated = true;
    spec.StartMaximized  = false;
    spec.EnableImGui     = true;
    spec.CloseOnEscape   = false;
    se::Application app(spec);
    app.PushLayer<mst::EditorLayer>();
    return app.Run();
}
