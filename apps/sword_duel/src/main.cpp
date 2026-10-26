#include "DuelLayer.h"
#include "dev/DevTools.h"
#include "engine/Application.h"

int main() {
    SwordDuel::InstallCrashHandler();
    se::ApplicationSpecification spec;
    spec.Name            = "Monster Engine - Duelo de Espadas";
    spec.WindowWidth     = 1600;
    spec.WindowHeight    = 900;
    spec.WindowDecorated = true;
    spec.VSync           = true;
    spec.StartMaximized  = false;
    spec.EnableImGui     = true;

    se::Application app(spec);
    app.PushLayer<SwordDuel::DuelLayer>();
    return app.Run();
}
