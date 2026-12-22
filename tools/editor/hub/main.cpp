#include <filesystem>

#include "HubLayer.h"
#include "Platform.h"
#include "engine/Application.h"

int main() {
    // The assets and templates are the ones beside the program, also when it is started from a
    // folder that has assets of its own, such as the repository's.
    namespace fs = std::filesystem;
    std::error_code ec;
    for (const fs::path& folder : {mst::ProgramFolder(), mst::ProgramFolder().parent_path()}) {
        if (!fs::exists(folder / "templates", ec)) continue;
        fs::current_path(folder, ec);
        break;
    }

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
