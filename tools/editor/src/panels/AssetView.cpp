#include "AssetView.h"

#include <glad/glad.h>
#include <imgui_internal.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <ctime>
#include <mutex>
#include <thread>
#include <utility>

#include "Platform.h"
#include "engine/audio/Audio.h"
#include "engine/ui/ImGuiTheme.h"

namespace fs = std::filesystem;

namespace mst {
namespace {

struct Wanted {
    int                opened = 0;  // another number each time a file is opened
    fs::path           path;
    fs::file_time_type time{};
    ShapeView          view;
    int                width = 0, height = 0;
};

bool Same(const Wanted& a, const Wanted& b) {
    return a.opened == b.opened && a.path == b.path && a.time == b.time && a.width == b.width &&
           a.height == b.height && a.view.yaw == b.view.yaw && a.view.pitch == b.view.pitch &&
           a.view.zoom == b.view.zoom && a.view.clip == b.view.clip &&
           a.view.seconds == b.view.seconds;
}

std::string DateOf(const fs::file_time_type& time) {
    using namespace std::chrono;
    const auto wall = time_point_cast<system_clock::duration>(
        time - fs::file_time_type::clock::now() + system_clock::now());
    const std::time_t at    = system_clock::to_time_t(wall);
    std::tm           local = {};
#ifdef _WIN32
    localtime_s(&local, &at);
#else
    localtime_r(&at, &local);
#endif
    char text[32];
    std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", &local);
    return text;
}

// Behind what is see-through.
void Checker(ImDrawList* list, ImVec2 low, ImVec2 high) {
    const float side  = std::round(ui::Em(0.7f));
    const ImU32 color = ImGui::GetColorU32(se::theme::Header);
    list->PushClipRect(low, high, true);
    for (int y = 0; low.y + static_cast<float>(y) * side < high.y; ++y)
        for (int x = y % 2; low.x + static_cast<float>(x) * side < high.x; x += 2) {
            const ImVec2 at(low.x + static_cast<float>(x) * side,
                            low.y + static_cast<float>(y) * side);
            list->AddRectFilled(at, {at.x + side, at.y + side}, color);
        }
    list->PopClipRect();
}

}  // namespace

struct AssetView::State {
    // ---- the panel's
    fs::path                         path;
    fs::file_time_type               time{};
    std::shared_ptr<const AssetFile> file;  // null while it is read
    uint32_t                         texture = 0;
    int                              width = 0, height = 0;
    ShapeView                        view;
    bool                             playing   = false;
    double                           soundFrom = -1.0;  // when it began; negative: silent
    double                           looked    = 0.0;
    bool                             folder    = false;
    size_t                           items     = 0;  // of the folder

    // ---- the thread's: it reads the file and draws its shape as the view turns
    std::mutex                       lock;
    std::condition_variable          wake;
    Wanted                           wanted;
    std::shared_ptr<const AssetFile> read;
    fs::path                         readPath;  // what `read` and `drawn` are of
    Pixels                           drawn;
    bool                             stop = false;
    std::thread                      worker;

    void Work() {
        Wanted                           now;
        std::shared_ptr<const AssetFile> file;
        Framing                          framing;
        int                              framed = -2;
        std::unique_lock                 guard(lock);
        for (;;) {
            wake.wait(guard, [&] { return stop || !Same(now, wanted); });
            if (stop) return;
            const bool other =
                now.opened != wanted.opened || now.path != wanted.path || now.time != wanted.time;
            now = wanted;
            guard.unlock();
            if (other) {
                framed = -2;
                file   = now.path.empty()
                             ? nullptr
                             : std::make_shared<const AssetFile>(ReadAsset(now.path, 1024));
                guard.lock();
                read = file, readPath = now.path, drawn = {};
                if (file) drawn = file->picture;
                guard.unlock();
            }
            Pixels pixels;
            if (file && file->shape && now.width > 0) {
                if (framed != now.view.clip)
                    framing = FrameOf(*file->shape, framed = now.view.clip);
                pixels = DrawShape(*file->shape, framing, now.view, now.width, now.height, false);
            }
            guard.lock();
            if (pixels) drawn = std::move(pixels);
        }
    }
};

AssetView::AssetView() : state_(std::make_unique<State>()) {}

AssetView::~AssetView() {
    Close();
    {
        std::lock_guard guard(state_->lock);
        state_->stop = true;
    }
    state_->wake.notify_all();
    if (state_->worker.joinable()) state_->worker.join();
}

void AssetView::Close() {
    State& s = *state_;
    if (s.path.empty()) return;
    if (s.soundFrom >= 0.0) StopWav();
    if (s.texture) glDeleteTextures(1, &s.texture);
    s.texture = 0, s.width = s.height = 0, s.soundFrom = -1.0, s.playing = false;
    s.path.clear(), s.file.reset();
    s.view = {};
    {
        std::lock_guard guard(s.lock);
        s.wanted = {.opened = s.wanted.opened + 1};
        s.read.reset(), s.drawn = {}, s.readPath.clear();
    }
    s.wake.notify_one();
}

void AssetView::SoundBar(ImVec2 low, ImVec2 high) {
    State&      s      = *state_;
    const float length = s.file->seconds;
    if (s.soundFrom < 0.0) return;
    const double at = ImGui::GetTime() - s.soundFrom;
    if (at > length) {
        s.soundFrom = -1.0;
        return;
    }
    const float x = low.x + (high.x - low.x) * static_cast<float>(at / length);
    ImGui::GetWindowDrawList()->AddLine({x, low.y}, {x, high.y},
                                        ImGui::GetColorU32(se::theme::Accent), ui::Em(0.12f));
}

void AssetView::Picture(Editor& editor) {
    State&       s     = *state_;
    const bool   shape = s.file && s.file->shape;
    const bool   sound = s.file && s.file->seconds > 0.0f;
    const float  width = ImGui::GetContentRegionAvail().x;
    const float  high  = std::round(std::min(sound ? width * 0.4f : width * 0.8f, ui::Em(20)));
    const ImVec2 low   = ImGui::GetCursorScreenPos(), end{low.x + width, low.y + high};
    ImDrawList*  list  = ImGui::GetWindowDrawList();
    ImGui::InvisibleButton("##preview", {width, high});
    list->AddRectFilled(low, end, ImGui::GetColorU32(se::theme::Background), ui::Em(0.3f));

    if (shape) {
        const ImGuiIO& io = ImGui::GetIO();
        if (ImGui::IsItemActive()) {
            s.view.yaw   = std::fmod(s.view.yaw - io.MouseDelta.x * 0.5f, 360.0f);
            s.view.pitch = std::clamp(s.view.pitch + io.MouseDelta.y * 0.5f, -89.0f, 89.0f);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);  // (else the panel scrolls)
            s.view.zoom = std::clamp(s.view.zoom * std::pow(1.15f, io.MouseWheel), 0.5f, 12.0f);
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                s.view.yaw = ShapeView{}.yaw, s.view.pitch = ShapeView{}.pitch, s.view.zoom = 1.0f;
        }
        const auto& clips = s.file->shape->clips;
        if (s.playing && s.view.clip >= 0) {
            const float length = clips[static_cast<size_t>(s.view.clip)]->GetDurationInSeconds();
            s.view.seconds += io.DeltaTime;
            if (length > 0.0f) s.view.seconds = std::fmod(s.view.seconds, length);
        }
    }

    // A scene has no other picture than its small one.
    uint32_t texture = s.texture;
    int      wide = s.width, tall = s.height;
    if (!texture) {
        const auto& small = editor.previews.Get(s.path);
        texture = small.texture, wide = small.width, tall = small.height;
    }
    const float pad = ui::Em(shape || sound ? 0.0f : 0.5f);
    if (!texture) {
        const auto look = LookOf(s.path, false);
        ui::DrawIcon(list, look.icon, {(low.x + end.x) * 0.5f, (low.y + end.y) * 0.5f}, ui::Em(4),
                     ImGui::GetColorU32(se::theme::Fade(look.color, s.file ? 1.0f : 0.4f)));
    } else if (sound) {
        list->AddImage(static_cast<ImTextureID>(texture), low, end);
        SoundBar(low, end);
    } else {
        const float  scale = std::min({(width - pad * 2) / static_cast<float>(wide),
                                       (high - pad * 2) / static_cast<float>(tall), 8.0f});
        const ImVec2 half(static_cast<float>(wide) * scale * 0.5f,
                          static_cast<float>(tall) * scale * 0.5f);
        const ImVec2 mid((low.x + end.x) * 0.5f, (low.y + end.y) * 0.5f);
        const ImVec2 from(mid.x - half.x, mid.y - half.y), to(mid.x + half.x, mid.y + half.y);
        if (!shape) Checker(list, from, to);
        DrawFitted(list, texture, wide, tall, from, to);
    }

    std::lock_guard guard(s.lock);
    s.wanted.path = s.path, s.wanted.time = s.time, s.wanted.view = s.view;
    // (Drawn by the processor: no larger than it needs to be to look sharp.)
    const float scale = std::min(1.0f, 640.0f / std::max(width, high));
    s.wanted.width    = static_cast<int>(width * scale),
    s.wanted.height   = static_cast<int>(high * scale);
}

void AssetView::Clips() {
    State&      s     = *state_;
    const auto& clips = s.file->shape->clips;
    if (clips.empty()) return;
    const auto name = [&](int i) {
        return i < 0 ? std::string("No animation") : clips[static_cast<size_t>(i)]->GetName();
    };
    const bool on = s.view.clip >= 0;
    if (ui::IconButton("##play", s.playing ? ui::Icon::Pause : ui::Icon::Play,
                       s.playing ? "Pause" : "Play the animation", s.playing)) {
        s.playing = !s.playing;
        if (!on) s.view.clip = 0, s.view.seconds = 0.0f;
    }
    ui::Space(0.3f);
    const bool choose = clips.size() > 1 || !s.file->shape->parts.empty();
    if (choose) {
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
        if (ImGui::BeginCombo("##clip", name(s.view.clip).c_str())) {
            for (int i = s.file->shape->parts.empty() ? 0 : -1; i < static_cast<int>(clips.size());
                 ++i) {
                ImGui::PushID(i);
                if (ImGui::Selectable(name(i).c_str(), i == s.view.clip))
                    s.view.clip = i, s.view.seconds = 0.0f, s.playing = i >= 0;
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ui::Space(0.3f);
    }
    const float length =
        s.view.clip >= 0 ? clips[static_cast<size_t>(s.view.clip)]->GetDurationInSeconds() : 0.0f;
    ImGui::BeginDisabled(length <= 0.0f);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderFloat("##time", &s.view.seconds, 0.0f, std::max(length, 0.01f), "%.2f s",
                           ImGuiSliderFlags_AlwaysClamp))
        s.playing = false;
    ImGui::EndDisabled();
}

// (Windows plays .wav files alone.)
static bool PlayFile(const std::filesystem::path& file) {
    if (file.extension() == ".wav") return PlayWav(file);
    se::PcmData pcm;
    return se::DecodeSoundFile(ToUtf8(file), pcm) &&
           PlaySamples(pcm.samples, pcm.channels, pcm.sampleRate);
}

void AssetView::Buttons(Editor& editor) {
    State&     s      = *state_;
    const auto look   = LookOf(s.path, s.folder);
    auto       beside = [first = true]() mutable {
        if (!std::exchange(first, false)) ui::Space(0.35f);
    };
    if (s.file && s.file->seconds > 0.0f) {
        beside();
        const bool on = s.soundFrom >= 0.0;
        if (ui::TextButton(on ? "Stop" : "Play", on ? ui::Icon::Stop : ui::Icon::Play)) {
            if (on) {
                StopWav(), s.soundFrom = -1.0;
            } else if (PlayFile(s.path)) {
                s.soundFrom = ImGui::GetTime();
            }
        }
    }
    if (look.icon == ui::Icon::Scene) {
        beside();
        if (ui::TextButton("Open", ui::Icon::Scene)) editor.openScene(s.path);
    }
    if (look.icon == ui::Icon::Person) {
        beside();
        if (ui::TextButton("Open", ui::Icon::Person)) editor.openGraph(s.path);
    }
    if (look.icon == ui::Icon::Model && s.file && s.file->shape && !s.file->shape->parts.empty()) {
        beside();
        if (ui::TextButton("Add to the scene", ui::Icon::Plus, false, !editor.document.Playing()))
            editor.next = [&editor, path = s.path] {
                editor.CreateFromAsset(path, editor.newEntityAt);
            };
    }
    beside();
    if (ui::TextButton("Show in Explorer", ui::Icon::Folder)) ShowInFolder(s.path);
}

void AssetView::Facts(Editor& editor) {
    State&          s = *state_;
    std::error_code ec;
    if (!ImGui::BeginTable("facts", 2, ImGuiTableFlags_SizingFixedFit)) return;
    ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch, 0.36f);
    ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 0.64f);
    const auto row = [](const char* name, const std::string& value) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::PushStyleColor(ImGuiCol_Text, se::theme::TextMuted);
        ImGui::TextUnformatted(name);
        ImGui::PopStyleColor();
        ImGui::TableNextColumn();
        ImGui::TextWrapped("%s", value.c_str());
    };
    if (s.folder) {
        row("Items", std::to_string(s.items));
    } else {
        // (The small picture's reading has them too, and may be there first.)
        for (const auto& fact : s.file ? s.file->facts : editor.previews.Get(s.path).facts)
            row(fact.name.c_str(), fact.value);
        row("File size", SizeOfFile(fs::file_size(s.path, ec)));
    }
    row("Changed", DateOf(s.time));
    row("Path", ToUtf8(s.path));
    ImGui::EndTable();
}

void AssetView::Draw(Editor& editor, const fs::path& path) {
    State&          s = *state_;
    std::error_code ec;
    if (path != s.path) {
        Close();
        s.path = path, s.looked = -1.0;
        if (!s.worker.joinable()) s.worker = std::thread([state = &s] { state->Work(); });
    }
    const bool folder = s.folder = fs::is_directory(path, ec);
    // Another program may write the file while it is shown.
    if (s.looked < 0.0 || ImGui::GetTime() - s.looked > 1.0) {
        s.looked = ImGui::GetTime();
        s.time   = fs::last_write_time(path, ec);
        s.items  = 0;
        if (folder)
            for (fs::directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec))
                ++s.items;
    }
    {
        Pixels drawn;
        {
            std::lock_guard guard(s.lock);
            if (s.readPath == path) {
                if (s.read && s.read != s.file) {
                    s.file = s.read;
                    if (s.file->shape) {
                        // An animation moves by itself, a model waits.
                        const ShapeView still = StillOf(*s.file->shape);
                        s.view.clip = still.clip, s.view.seconds = 0.0f;
                        // (A model's pose is a clip of one frame.)
                        s.playing =
                            still.clip >= 0 && s.file->shape->clips[static_cast<size_t>(still.clip)]
                                                       ->GetDurationInSeconds() > 0.1f;
                    }
                }
                drawn = std::exchange(s.drawn, {});
            }
        }
        if (drawn)
            s.width = drawn.width, s.height = drawn.height, s.texture = ToTexture(s.texture, drawn);
    }

    const auto   look = LookOf(path, folder);
    const ImVec2 at   = ImGui::GetCursorScreenPos();
    ui::DrawIcon(ImGui::GetWindowDrawList(), look.icon,
                 {at.x + ui::Em(0.7f), at.y + ImGui::GetFrameHeight() * 0.5f}, ui::Em(1.2f),
                 ImGui::GetColorU32(look.color));
    ImGui::Dummy({ui::Em(1.5f), ImGui::GetFrameHeight()});
    ImGui::SameLine(0, ui::Em(0.3f));
    ImGui::AlignTextToFramePadding();
    const std::string kind = s.file && !s.file->kind.empty() ? s.file->kind : look.kind;
    const float       room =
        ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(kind.c_str()).x - ui::Em(0.8f);
    const ImVec2      from = ImGui::GetCursorScreenPos();
    const std::string name = ToUtf8(path.filename());
    ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(),
                              {from.x, from.y + ImGui::GetStyle().FramePadding.y},
                              {from.x + room, from.y + ImGui::GetFrameHeight()}, from.x + room,
                              name.c_str(), nullptr, nullptr);
    ImGui::Dummy({room, ImGui::GetFrameHeight()});
    ui::Tip(name.c_str());
    ImGui::SameLine(0, ui::Em(0.8f));
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", kind.c_str());
    ImGui::Dummy({0, ui::Em(0.15f)});

    if (!folder) {
        if (HasPreview(path)) {
            Picture(editor);
        } else {
            std::lock_guard guard(s.lock);
            s.wanted.path = s.path, s.wanted.time = s.time;
        }
        s.wake.notify_one();
        if (s.file && s.file->shape) Clips();
        ImGui::Dummy({0, ui::Em(0.15f)});
    }
    Buttons(editor);
    ImGui::Dummy({0, ui::Em(0.3f)});
    if (!folder && HasPreview(path) && s.file && !s.file->shape && !s.file->picture &&
        s.file->facts.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, se::theme::Warning);
        ImGui::TextWrapped(
            "This file cannot be read: it is damaged, or of a kind that is not known.");
        ImGui::PopStyleColor();
        ImGui::Dummy({0, ui::Em(0.3f)});
    }
    Facts(editor);
    if (s.file && !s.file->text.empty()) {
        ImGui::Dummy({0, ui::Em(0.3f)});
        ImGui::PushStyleColor(ImGuiCol_ChildBg, se::theme::Background);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {ui::Em(0.5f), ui::Em(0.4f)});
        if (ImGui::BeginChild("text", {0, std::max(ImGui::GetContentRegionAvail().y, ui::Em(12))},
                              ImGuiChildFlags_AlwaysUseWindowPadding,
                              ImGuiWindowFlags_HorizontalScrollbar))
            ImGui::TextUnformatted(s.file->text.data(), s.file->text.data() + s.file->text.size());
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }
}

}  // namespace mst
