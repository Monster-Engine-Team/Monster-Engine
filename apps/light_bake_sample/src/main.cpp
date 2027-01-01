// light_bake_sample <file.bake>                        flies through a baked place
//   --shot <file.bake> <out.f32> [--light-only]        what its own camera sees, 640 x 360, three floats a pixel, rows from the top
//   --check                                            the baked light against what it must show
//   --rooms, --cabins, --window or --costs <dir> [quality]      scenes for tools/bake_cycles.py
//   --probes <dir>                                    the same rooms lit by baked world probes
#include <GLFW/glfw3.h>

#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "Checks.h"
#include "OffScreen.h"
#include "Viewer.h"
#include "engine/Application.h"

namespace {

int Shot(se::SceneRenderer& renderer, const std::string& from, const std::string& to, bool lightOnly) {
    se::BakedScene scene;
    if (!se::ReadBakedScene(from, scene)) return std::printf("cannot read %s\n", from.c_str()), 1;
    const se::BakedSceneDrawing room(scene);
    room.GiveSky(renderer);
    renderer.SetOcclusionCullingEnabled(false);
    renderer.SetDebugMode(lightOnly ? 13 : 0);
    Camera camera;
    sample::Place(camera, scene);
    sample::Picture picture = sample::DrawOffScreen(renderer, camera, 640, 360, 4, [&] { room.Submit(renderer); });
    for (glm::vec3& p : picture.pixels) p /= renderer.GetPreExposure();
    std::ofstream file(to, std::ios::binary);
    file.write(reinterpret_cast<const char*>(picture.pixels.data()), static_cast<std::streamsize>(picture.pixels.size() * sizeof(glm::vec3)));
    file.close();
    if (!file) return std::printf("cannot write %s\n", to.c_str()), 1;
    std::printf("shot: %s, %d x %d\n", to.c_str(), picture.width, picture.height);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> args(argv + 1, argv + argc);
    const std::string              what  = args.empty() ? "" : args[0];
    const bool                     check = what == "--check" && args.size() == 1;
    const bool                     probes = (what == "--probes" && args.size() == 2) || (what == "--hybrid" && args.size() == 3);
    const bool rooms = (what == "--rooms" || what == "--cabins" || what == "--window" || what == "--costs") &&
                       (args.size() == 2 || (args.size() == 3 && (args[2] == "--full-paths" || args[2] == "--draft" || args[2] == "--fine")));
    const bool                     shot  = what == "--shot" && (args.size() == 3 || (args.size() == 4 && args[3] == "--light-only"));
    const bool                     fly   = args.size() == 1 && what.rfind("--", 0) != 0;
    if (!check && !shot && !fly && !rooms && !probes) {
        std::printf("usage: %s <file.bake>\n       %s --shot <file.bake> <out.f32> [--light-only]\n       %s --check\n", argv[0], argv[0], argv[0]);
        std::printf("       %s --rooms|--cabins|--window|--costs <directory> [--full-paths|--draft|--fine]\n", argv[0]);
        std::printf("       %s --probes <directory> | --hybrid <directory> <surface-directory>\n", argv[0]);
        return 1;
    }
    if (!fly) {
        glfwInit();
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        glfwWindowHint(GLFW_FOCUSED, GLFW_FALSE);
        glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
    }
    se::Application app({.Name = "Light bake sample", .WindowWidth = fly ? 1600u : 640u, .WindowHeight = fly ? 900u : 360u, .WindowDecorated = true, .VSync = false, .StartMaximized = false});
    if (fly) {
        app.PushLayer<sample::ViewerLayer>(args[0]);
        return app.Run();
    }
    se::SceneRenderer& renderer = app.GetRenderer().GetSceneRenderer();
    if (probes) return sample::ProbeRooms(renderer, args[1], args.size() == 3 ? args[2] : "");
    if (rooms) {
        if (sample::BakeRooms(args[1], what, args.size() == 3 ? args[2] : "")) return 1;
        std::ifstream names(args[1] + "/rooms.txt");
        if (!names) return 1;
        for (std::string name; names >> name;) {
            const std::string path = args[1] + "/" + name;
            if (Shot(renderer, path + ".bake", path + ".f32", true)) return 1;
        }
        return names.eof() ? 0 : 1;
    }
    return check ? sample::CheckBakedLight(renderer) : Shot(renderer, args[1], args[2], args.size() == 4);
}
