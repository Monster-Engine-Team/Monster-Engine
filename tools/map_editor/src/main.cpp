#include <iostream>
#include <memory>

#include "MapEditorLayer.h"
#include "engine/Application.h"
#include "engine/Log.h"
#include "engine/core/Project.h"

int main(int argc, char** argv) {
    std::cout << "Starting Map Editor..." << std::endl;

    std::string error;
    if (!se::Project::OpenFromArgs(argc, argv, &error)) {
        std::cerr << "Cannot open the project: " << error << std::endl;
        return 1;
    }

    try {
        se::ApplicationSpecification spec;
        spec.Name           = "Monster_engine_Map_Editor";
        spec.WindowWidth    = 1600;
        spec.WindowHeight   = 900;
        spec.VSync          = true;
        spec.Resizable      = true;
        spec.StartMaximized = false;
        spec.EnableImGui    = true;
        spec.CloseOnEscape  = false;

        se::Application app(spec);

        SE_LOG_INFO("Map Editor: Application created, pushing layer");
        app.PushLayer<mst::MapEditorLayer>();

        SE_LOG_INFO("Map Editor: Entering main loop");
        app.Run();
    } catch (const std::exception& e) {
        std::cerr << "Exception: " << e.what() << std::endl;
        return 1;
    } catch (...) {
        std::cerr << "Unknown exception" << std::endl;
        return 1;
    }

    SE_LOG_INFO("Map Editor shutting down");
    return 0;
}
