#include "engine/Application.h"
#include "engine/Log.h"
#include "engine/core/Project.h"
#include "UIEditorLayer.h"

#include <filesystem>
#include <iostream>
#include <exception>

int main(int argc, char** argv) {
    std::cout << "Starting UI Editor..." << std::endl;

    // ui_editor [--project <folder>] [file.rml]
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--project") {
            ++i;
        } else {
            // (Whole: opening a project changes the folder.)
            ued::UIEditorLayer::startFile = std::filesystem::absolute(argv[i]).string();
        }
    }

    std::string error;
    if (!se::Project::OpenFromArgs(argc, argv, &error)) {
        std::cerr << "Cannot open the project: " << error << std::endl;
        return 1;
    }

    try {
        se::ApplicationSpecification spec;
        spec.Name = "Monster_engine_UI_Editor";
        spec.WindowWidth = 1600;
        spec.WindowHeight = 900;
        spec.VSync = true;
        spec.Resizable = true;
        spec.StartMaximized = true;
        spec.EnableImGui = true;
        spec.CloseOnEscape = false;  // (it would drop unsaved work)

        se::Application app(spec);

        SE_LOG_INFO("UI Editor: Application created, pushing layer");
        app.PushLayer<ued::UIEditorLayer>();

        SE_LOG_INFO("UI Editor: Entering main loop");
        app.Run();
    } catch (const std::exception& e) {
        std::cerr << "Exception: " << e.what() << std::endl;
        return 1;
    } catch (...) {
        std::cerr << "Unknown exception" << std::endl;
        return 1;
    }

    SE_LOG_INFO("UI Editor shutting down");
    return 0;
}

