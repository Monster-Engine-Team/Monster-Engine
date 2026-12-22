#include "HubLayer.h"
#include "engine/Application.h"

int main() {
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
