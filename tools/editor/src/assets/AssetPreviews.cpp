#include "AssetPreviews.h"

#include <glad/glad.h>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>

#include "Platform.h"
#include "engine/core/DiskCache.h"

namespace fs = std::filesystem;

namespace mst {
namespace {

constexpr int      kSide    = 256;
constexpr uint32_t kVersion = 1;    // another number when the pictures are made in another way
constexpr size_t   kMost    = 400;  // textures kept

// The file as it is now: a change gives another one.
uint64_t KeyOf(const fs::path& path) {
    std::error_code ec, no;
    const auto      size = fs::file_size(path, ec);
    const auto      time = fs::last_write_time(path, no);
    if (ec || no) return 0;
    return se::Hasher()
        .Str(ToUtf8(path))
        .Pod(static_cast<uint64_t>(size))
        .Pod(static_cast<int64_t>(time.time_since_epoch().count()))
        .Value();
}

struct Made {
    Pixels                 picture;
    std::string            kind;
    std::vector<AssetFact> facts;
};

bool FromCache(uint64_t key, Made& out) {
    const auto blob = se::DiskCache::Open("preview", kVersion, key);
    if (!blob) return false;
    se::BlobReader in(blob.Data(), blob.Size());
    uint32_t       count = 0;
    in.Pod(out.picture.width), in.Pod(out.picture.height), in.Vec(out.picture.rgba);
    in.Str(out.kind), in.Pod(count);
    for (uint32_t i = 0; i < count && in.Ok(); ++i) {
        AssetFact fact;
        in.Str(fact.name), in.Str(fact.value);
        out.facts.push_back(std::move(fact));
    }
    const auto& p = out.picture;
    return in.AtEnd() && p.width >= 0 && p.height >= 0 &&
           p.rgba.size() == static_cast<size_t>(p.width) * p.height * 4;
}

void ToCache(uint64_t key, const Made& made) {
    se::BlobWriter out;
    out.Pod(made.picture.width), out.Pod(made.picture.height), out.Vec(made.picture.rgba);
    out.Str(made.kind), out.Pod(static_cast<uint32_t>(made.facts.size()));
    for (const auto& fact : made.facts) out.Str(fact.name), out.Str(fact.value);
    se::DiskCache::Write("preview", kVersion, key, out.bytes.data(), out.bytes.size());
}

Made Make(const fs::path& path) {
    AssetFile file = ReadAsset(path, kSide);
    Made made{Shrunk(std::move(file.picture), kSide), std::move(file.kind), std::move(file.facts)};
    if (file.shape) {
        const ShapeView view = StillOf(*file.shape);
        made.picture =
            DrawShape(*file.shape, FrameOf(*file.shape, view.clip), view, kSide, kSide, true);
    }
    return made;
}

}  // namespace

struct AssetPreviews::State {
    struct Entry {
        AssetPreview shown;
        uint64_t     key    = 0;  // of the file that is shown, or being read
        uint64_t     asked  = 0;  // the frame
        uint64_t     looked = 0;
        bool         busy   = false;
    };
    struct Job {
        std::string name;
        fs::path    path;
        uint64_t    key = 0, asked = 0;
    };
    struct Done {
        std::string name;
        uint64_t    key = 0;
        Made        made;
        bool        dropped = false;  // never begun
    };

    std::unordered_map<std::string, Entry> entries;
    uint64_t                               frame    = 1;
    size_t                                 textures = 0;

    std::mutex               lock;  // of what is below
    std::condition_variable  wake;
    std::vector<Job>         jobs;
    std::deque<Done>         done;
    uint64_t                 now  = 1;
    bool                     stop = false;
    std::vector<std::thread> workers;

    void Work() {
        std::unique_lock guard(lock);
        for (;;) {
            wake.wait(guard, [&] { return stop || !jobs.empty(); });
            if (stop) return;
            // What was asked for last is what is on screen now.
            const auto it =
                std::max_element(jobs.begin(), jobs.end(),
                                 [](const Job& a, const Job& b) { return a.asked < b.asked; });
            Job job = std::move(*it);
            jobs.erase(it);
            Done one{job.name, job.key, {}, job.asked + 30 < now};
            if (!one.dropped) {
                guard.unlock();
                if (!FromCache(job.key, one.made)) {
                    one.made = Make(job.path);
                    ToCache(job.key, one.made);
                }
                guard.lock();
            }
            done.push_back(std::move(one));
        }
    }

    void Free(Entry& entry) {
        if (entry.shown.texture) glDeleteTextures(1, &entry.shown.texture), --textures;
        entry.shown.texture = 0;
    }

    void Show(Entry& entry, Made made) {
        auto& shown = entry.shown;
        shown.ready = true, shown.kind = std::move(made.kind), shown.facts = std::move(made.facts);
        shown.width = made.picture.width, shown.height = made.picture.height;
        if (!made.picture) {
            Free(entry);
            return;
        }
        if (!shown.texture) ++textures;
        shown.texture = ToTexture(shown.texture, made.picture);
    }
};

AssetPreviews::AssetPreviews() : state_(std::make_unique<State>()) {
    // (Two, so that a large model does not hold up the rest.)
    for (int i = 0; i < 2; ++i) state_->workers.emplace_back([s = state_.get()] { s->Work(); });
}

AssetPreviews::~AssetPreviews() {
    {
        std::lock_guard guard(state_->lock);
        state_->stop = true;
    }
    state_->wake.notify_all();
    for (auto& worker : state_->workers) worker.join();
    for (auto& [name, entry] : state_->entries) state_->Free(entry);
}

const AssetPreview& AssetPreviews::Get(const fs::path& path) {
    State&            s     = *state_;
    const std::string name  = ToUtf8(path);
    State::Entry&     entry = s.entries[name];
    const bool        seen  = entry.asked + 2 >= s.frame;  // (without a pause)
    entry.asked             = s.frame;
    if (!HasPreview(path)) {
        entry.shown.ready = true;
        return entry.shown;
    }
    if (entry.busy) {
        std::lock_guard guard(s.lock);
        for (auto& job : s.jobs)
            if (job.name == name) job.asked = s.frame;
        return entry.shown;
    }
    // Another program may have written the file.
    if (seen && entry.looked != 0 && s.frame - entry.looked < 60) return entry.shown;
    entry.looked       = s.frame;
    const uint64_t key = KeyOf(path);
    if (key == 0 || key == entry.key) return entry.shown;
    entry.key = key, entry.busy = true;
    {
        std::lock_guard guard(s.lock);
        s.jobs.push_back({name, path, key, s.frame});
    }
    s.wake.notify_one();
    return entry.shown;
}

void AssetPreviews::Keep(const fs::path& path, const std::vector<uint8_t>& rgba, int width,
                         int height) {
    if (width < 1 || height < 1 || rgba.size() < static_cast<size_t>(width) * height * 4) return;
    Pixels picture{width, height, std::vector<uint8_t>(static_cast<size_t>(width) * height * 4)};
    const size_t row = static_cast<size_t>(width) * 4;
    for (int y = 0; y < height; ++y)
        std::copy_n(rgba.begin() + static_cast<ptrdiff_t>((height - 1 - y) * row), row,
                    picture.rgba.begin() + static_cast<ptrdiff_t>(y * row));
    for (size_t i = 3; i < picture.rgba.size(); i += 4) picture.rgba[i] = 255;
    AssetFile      file = ReadAsset(path, kSide);
    Made           made{Shrunk(std::move(picture), kSide), {}, std::move(file.facts)};
    const uint64_t key = KeyOf(path);
    if (key == 0) return;
    ToCache(key, made);
    auto& entry = state_->entries[ToUtf8(path)];
    entry.key   = key;  // (a reading of the file as it was is thrown away)
    state_->Show(entry, std::move(made));
}

void AssetPreviews::Update() {
    State&                  s = *state_;
    std::deque<State::Done> done;
    ++s.frame;
    {
        std::lock_guard guard(s.lock);
        s.now = s.frame;
        // A few each frame: a folder of them must not be felt.
        for (int i = 0; i < 8 && !s.done.empty(); ++i)
            done.push_back(std::move(s.done.front())), s.done.pop_front();
    }
    for (auto& one : done) {
        auto& entry = s.entries[one.name];
        entry.busy  = false;
        if (entry.key != one.key) continue;
        if (one.dropped) {
            entry.key = 0, entry.looked = 0;
        } else {
            s.Show(entry, std::move(one.made));
        }
    }
    if (s.textures <= kMost || s.frame % 60 != 0) return;
    // Those not seen for longest go. They are read from the cache when they are shown again.
    std::vector<State::Entry*> old;
    for (auto& [name, entry] : s.entries)
        if (entry.shown.texture && !entry.busy && entry.asked + 120 < s.frame)
            old.push_back(&entry);
    std::sort(old.begin(), old.end(), [](auto* a, auto* b) { return a->asked < b->asked; });
    for (auto* entry : old) {
        if (s.textures <= kMost * 3 / 4) break;
        s.Free(*entry);
        entry->key = 0, entry->looked = 0, entry->shown.ready = false;
    }
}

uint32_t ToTexture(uint32_t texture, const Pixels& pixels) {
    if (!texture) glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, pixels.width, pixels.height, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, pixels.rgba.data());
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    return texture;
}

void DrawFitted(ImDrawList* list, uint32_t texture, int width, int height, ImVec2 low, ImVec2 high,
                float rounding, float alpha) {
    if (!texture || width < 1 || height < 1) return;
    const ImVec2 room(high.x - low.x, high.y - low.y);
    const float  scale =
        std::min(room.x / static_cast<float>(width), room.y / static_cast<float>(height));
    const ImVec2 size(static_cast<float>(width) * scale, static_cast<float>(height) * scale);
    const ImVec2 at(low.x + (room.x - size.x) * 0.5f, low.y + (room.y - size.y) * 0.5f);
    list->AddImageRounded(static_cast<ImTextureID>(texture), at, {at.x + size.x, at.y + size.y},
                          {0, 0}, {1, 1}, ImGui::GetColorU32(ImVec4(1, 1, 1, alpha)), rounding);
}

}  // namespace mst
