#include "TestRun.h"

#include <GLFW/glfw3.h>
#include <glad/glad.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "Picture.h"
#include "Platform.h"
#include "engine/Application.h"
#include "engine/Log.h"
#include "engine/renderer/StageDump.h"
#include "engine/input/GamepadManager.h"
#include "engine/input/InputManager.h"

namespace fs = std::filesystem;

namespace mst {

namespace {

const char* const kUsage =
    "  --frames <n>            plays n frames of 1/60 s, without a window, and ends\n"
    "  --scene <file>          instead of the first scene\n"
    "  --size <w>x<h>          of the picture; 1280x720 if left out\n"
    "  --stages <frame>:<dir> writes the raw pipeline layers for one frame\n"
    "  --shot [<frame>:]<file> writes a frame as PNG; the last if left out\n"
    "  --key <name>@<frames>   holds a key or mouse button: W@10-60, Space@70, MouseLeft@5\n"
    "  --click <x>,<y>@<frame> clicks there, in pixels from the picture's top left\n"
    "  --pad <name>@<frames>   holds a gamepad's button or stick: A@30, LeftX=-1@10-60\n"
    "  --save <folder>         for the cache, logs and settings, instead of one for tests\n"
    "  --window                shows the window\n"
    "  --real-time             goes by the clock, not 1/60 s a frame\n"
    "  -- <anything>           for the game's own code\n";

// "10-60" or "70".
bool ReadFrames(const std::string& text, int& from, int& to) {
    char      more  = 0;
    const int count = std::sscanf(text.c_str(), "%d-%d%c", &from, &to, &more);
    if (count == 1 && text.find('-') == std::string::npos) {
        to = from;
        return from > 0 && text.find_first_not_of("0123456789") == std::string::npos;
    }
    return count == 2 && from > 0 && to >= from;
}

}  // namespace

bool TestRun::ReadPress(const std::string& option, const std::string& text) {
    const size_t at = text.rfind('@');
    if (at == std::string::npos) return false;
    Press       press;
    std::string name = text.substr(0, at);
    if (!ReadFrames(text.substr(at + 1), press.from, press.to)) return false;
    if (option == "--click") {
        char more  = 0;
        press.kind = Press::Kind::Click;
        if (std::sscanf(name.c_str(), "%f,%f%c", &press.x, &press.y, &more) != 2) return false;
    } else if (option == "--key") {
        se::KeyCode     key    = 0;
        se::MouseButton button = 0;
        // (The mouse's names first only when they say so: "Left" is a key.)
        if (se::InputManager::TryParseKey(name, &key)) {
            press.code = key;
        } else if (se::InputManager::TryParseMouseButton(name, &button)) {
            press.kind = Press::Kind::Mouse, press.code = button;
        } else {
            return false;
        }
    } else {
        press.kind = Press::Kind::Pad, press.x = 1.0f;
        const size_t equal = name.find('=');
        if (equal != std::string::npos) {
            press.x = std::strtof(name.c_str() + equal + 1, nullptr);
            name.resize(equal);
        }
        se::GamepadButton button = 0;
        se::GamepadAxis   axis   = 0;
        if (se::InputManager::TryParseGamepadButton(name, &button)) {
            press.code = button;
        } else if (se::InputManager::TryParseGamepadAxis(name, &axis)) {
            press.kind = Press::Kind::Axis, press.code = axis;
        } else {
            return false;
        }
    }
    presses_.push_back(press);
    return true;
}

bool TestRun::Read(const std::vector<std::string>& args, std::string* error) {
    static const std::vector<std::string> valued = {"--frames", "--scene", "--size", "--shot", "--stages",
                                                    "--key",    "--click", "--pad",  "--save"},
                                          alone  = {"--window", "--real-time", "--cook-textures"};
    const auto among = [](const std::vector<std::string>& all, const std::string& one) {
        return std::find(all.begin(), all.end(), one) != all.end();
    };
    const auto end = std::find(args.begin(), args.end(), "--");
    wanted_        = std::any_of(args.begin(), end, [&](const std::string& a) {
        return among(valued, a) || among(alone, a);
    });
    if (!wanted_) return true;
    for (auto it = args.begin(); it != end; ++it) {
        const std::string& option = *it;
        const auto         wrong  = [&](const std::string& why) {
            *error = option + why + "\n" + kUsage;
            return false;
        };
        if (option == "--cook-textures") {
            cookTextures = true;
            continue;
        }
        if (option == "--window") {
            window_ = true;
            continue;
        }
        if (option == "--real-time") {
            realTime_ = true;
            continue;
        }
        if (!among(valued, option)) return wrong(" is not known. There are:");
        if (++it == end) {
            --it;
            return wrong(" needs a value. There are:");
        }
        const std::string& value = *it;
        char               more  = 0;
        bool               good  = !value.empty();
        if (option == "--frames") {
            good = std::sscanf(value.c_str(), "%d%c", &frames_, &more) == 1 && frames_ > 0;
        } else if (option == "--size") {
            good = std::sscanf(value.c_str(), "%dx%d%c", &width, &height, &more) == 2 &&
                   std::min(width, height) >= 16 && std::max(width, height) <= 8192;
        } else if (option == "--scene") {
            scene = value;
        } else if (option == "--save") {
            save = fs::absolute(FromUtf8(value));
        } else if (option == "--shot" || option == "--stages") {
            // (Not the colon of a drive.)
            Picture      picture;
            const size_t digits = value.find_first_not_of("0123456789");
            const bool framed = digits != 0 && digits != std::string::npos && value[digits] == ':';
            if (framed) picture.frame = std::atoi(value.c_str());
            const std::string file = framed ? value.substr(digits + 1) : value;
            good                   = !file.empty() && (!framed || picture.frame > 0);
            // Before the program goes to its own folder.
            if (option == "--stages") {
                good = good && framed && !stageFrame_;
                if (good) {
                    stageFrame_ = picture.frame;
                    stageDir_   = ToUtf8(fs::absolute(FromUtf8(file)));
                }
            } else if (good) {
                picture.file = fs::absolute(FromUtf8(file));
                pictures_.push_back(picture);
            }
        } else {
            good = ReadPress(option, value);
        }
        if (!good) {
            *error = option + " cannot be '" + value + "'. There are:\n" + kUsage;
            return false;
        }
    }
    if (stageFrame_ > frames_) {
        *error = "--stages: the frame must be in the range given by --frames";
        return false;
    }
    if (!frames_ && !(pictures_.empty() && presses_.empty())) {
        *error = "--shot, --key, --click and --pad go with --frames";
        return false;
    }
    for (const auto& picture : pictures_)
        if (picture.frame > frames_) {
            *error = "--shot: there is no frame " + std::to_string(picture.frame);
            return false;
        }
    return true;
}

void TestRun::Begin() {
    ++frame_;
    if (stageFrame_ == frame_) se::StageDump::Arm(stageDir_);
    if (!frames_) return;
    if (frame_ == 1) from_ = last_ = glfwGetTime();
    auto&            input = se::InputManager::Get();
    se::GamepadState pad;
    bool             padded = false;
    for (const auto& p : presses_) {
        const bool down = frame_ == p.from, up = frame_ == p.to + 1;
        const bool held = frame_ >= p.from && frame_ <= p.to;
        switch (p.kind) {
            case Press::Kind::Key:
                if (down) input.OnKeyPressed(static_cast<se::KeyCode>(p.code));
                if (up) input.OnKeyReleased(static_cast<se::KeyCode>(p.code));
                break;
            case Press::Kind::Click:
                if (down) input.OnMouseMoved(p.x, p.y);
                [[fallthrough]];
            case Press::Kind::Mouse:
                if (down) input.OnMouseButtonPressed(static_cast<se::MouseButton>(p.code));
                if (up) input.OnMouseButtonReleased(static_cast<se::MouseButton>(p.code));
                break;
            case Press::Kind::Pad:
                padded = true;
                if (held) pad.buttons[p.code] = true;
                break;
            case Press::Kind::Axis:
                padded = true;
                if (held) pad.axes[p.code] = p.x;
                break;
        }
    }
    if (padded) se::GamepadManager::Get().Simulate(pad);
}

bool TestRun::End() {
    if (stageFrame_ && stageFrame_ == frame_) se::StageDump::EndFrame();
    if (!frames_) return false;
    const bool over = frame_ >= frames_;
    for (const auto& picture : pictures_)
        if (picture.frame == frame_ || (over && picture.frame == 0)) Take(picture.file);
    // The first frame is not like the others: it compiles the shaders.
    const double now = glfwGetTime();
    if (frame_ == 1) first_ = now - from_;
    if (frame_ > 1) slowest_ = std::max(slowest_, now - last_);
    last_ = now;
    if (over) Report();
    return over;
}

void TestRun::Take(const fs::path& file) {
    const auto& window = se::Application::Get().GetWindow();
    const int   w = static_cast<int>(window.GetWidth()), h = static_cast<int>(window.GetHeight());
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    if (w != width || h != height)
        SE_LOG_WARN("The window is {}x{}, not {}x{}: the screen has no room", w, h, width, height);
    if (SavePicture(file, rgba, w, h, w, h)) {
        std::printf("Frame %d: %s\n", frame_, ToUtf8(file).c_str());
    } else {
        SE_LOG_ERROR("Cannot write {}", ToUtf8(file));
    }
}

void TestRun::Report() const {
    const double rest = last_ - from_ - first_;
    std::printf(
        "%d frames of %dx%d: the first %.2f s, the others %.2f ms each, %.2f ms the slowest\n",
        frames_, width, height, first_, rest * 1000.0 / std::max(1, frames_ - 1),
        slowest_ * 1000.0);
    std::fflush(stdout);
}

}  // namespace mst
