#include "engine/perf/FrameLog.h"

#include "engine/gfx/VkGl.h"

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <limits>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace se::perf {

namespace {

enum class Kind : uint8_t { Name, Thread, Frame, Cpu, Gpu, GpuFrame, Count, Note };  // (tools/frame_log.py has the same list)

struct Event {
    int64_t  start = 0;    // ns
    uint32_t took  = 0;    // ns; of a Count: the name of whose it is and one more, 0 for the frame's; of a Name or Thread: the bytes of its text, which follow in whole events
    uint32_t frame = 0;
    float    value = 0.0f;  // of a Cpu: the number of what it was for and one more, 0 for none
    uint16_t name  = 0;
    uint8_t  lane  = 0;
    Kind     kind  = Kind::Frame;
};
static_assert(sizeof(Event) == 24);

using Chunk = std::vector<Event>;

constexpr uint32_t kMagic = 0x4C464553, kVersion = 2;  // "SEFL"
constexpr size_t   kWriteAt    = 4096;                 // events gathered before they go to the writer
constexpr size_t   kFramesHeld = 12;                   // slowOnly: frames kept back in case the next is slow
constexpr uint32_t kFramesAfter = 8;                   // ... and written after it, the GPU's times of it among them
constexpr size_t   kMostNames   = 60000;
constexpr uint32_t kMemoryEvery = 60;                  // frames between two looks at who holds the memory
constexpr size_t   kMostEvents  = (size_t{16} << 20) / sizeof(Event);  // slowOnly: the file ends there

uint32_t Took(int64_t from, int64_t to) {
    return static_cast<uint32_t>(std::clamp<int64_t>(to - from, 0, std::numeric_limits<uint32_t>::max()));
}

uint32_t TookMs(double ms) { return Took(0, static_cast<int64_t>(ms * 1e6)); }

// This thread's place among the lanes, given back when it ends.
struct Lane {
    int  at = -1;
    ~Lane();
};
thread_local Lane t_lane;

// Writes to the disk on a thread of its own: a slow disk makes no slow frame.
class Writer {
public:
    explicit Writer(std::FILE* file) : file_(file), thread_([this] { Work(); }) {}
    ~Writer() {
        {
            std::lock_guard lock(mutex_);
            ending_ = true;
        }
        more_.notify_one();
        thread_.join();
        std::fclose(file_);
    }
    void Write(Chunk&& events) {
        {
            std::lock_guard lock(mutex_);
            waiting_.push_back(std::move(events));
        }
        more_.notify_one();
    }

private:
    void Work() {
        std::unique_lock lock(mutex_);
        while (true) {
            more_.wait(lock, [this] { return ending_ || !waiting_.empty(); });
            if (waiting_.empty()) return;
            const Chunk events = std::move(waiting_.front());
            waiting_.pop_front();
            lock.unlock();
            std::fwrite(events.data(), sizeof(Event), events.size(), file_);
            lock.lock();
        }
    }

    std::FILE*              file_;
    std::mutex              mutex_;
    std::condition_variable more_;
    std::deque<Chunk>       waiting_;
    bool                    ending_ = false;
    std::thread             thread_;  // (last: it uses all of the above)
};

Lane::~Lane() {
    if (at >= 0) FrameLog::Get().LeaveLane(at);
}

}  // namespace

struct FrameLog::Impl {
    std::mutex                                mutex;
    Options                                   options;
    std::unique_ptr<Writer>                   writer;
    Chunk                                     now;
    std::deque<Chunk>                         held;  // slowOnly: the frames before this one
    std::unordered_map<const char*, uint16_t> ids;
    std::unordered_map<std::string, uint16_t> idsOfText;
    std::vector<std::string>                  names;
    std::vector<std::string>                  lanes;
    std::vector<int>                          lanesFree;
    size_t                                    namesWritten = 0, lanesWritten = 0, written = 0;
    int64_t                                   frameStart = 0;
    double                                    usualMs    = 0.0;
    uint32_t                                  writeUntil = 0;

    uint16_t IdOf(const char* name) {
        const auto [at, isNew] = ids.try_emplace(name, uint16_t{0});
        if (isNew) at->second = IdOfText(name);  // (one text may be a literal of several files)
        return at->second;
    }

    uint16_t IdOfText(const std::string& text) {
        if (names.size() == kMostNames && !idsOfText.count(text)) return IdOfText("(too many names)");
        const auto [at, isNew] = idsOfText.try_emplace(text, static_cast<uint16_t>(names.size()));
        if (isNew) names.push_back(text);
        return at->second;
    }

    uint8_t LaneOfThisThread(const std::string& name = "unnamed thread") {
        if (t_lane.at >= 0) return static_cast<uint8_t>(t_lane.at);
        const auto left = std::find_if(lanesFree.begin(), lanesFree.end(), [&](int lane) { return lanes[static_cast<size_t>(lane)] == name; });
        if (left != lanesFree.end()) {
            t_lane.at = *left;
            lanesFree.erase(left);
        } else {
            if (lanes.size() < 256) lanes.push_back(name);
            t_lane.at = static_cast<int>(lanes.size()) - 1;
        }
        return static_cast<uint8_t>(t_lane.at);
    }

    static void AddText(Chunk& to, Event head, const std::string& text) {
        head.took = static_cast<uint32_t>(text.size());
        to.push_back(head);
        const size_t at = to.size();
        to.resize(at + (text.size() + sizeof(Event) - 1) / sizeof(Event));
        text.copy(reinterpret_cast<char*>(to.data() + at), text.size());
    }

    void Write(Chunk&& events) {
        if (events.empty() || !writer) return;
        Chunk texts;
        for (; namesWritten < names.size(); ++namesWritten)
            AddText(texts, {.name = static_cast<uint16_t>(namesWritten), .kind = Kind::Name}, names[namesWritten]);
        for (; lanesWritten < lanes.size(); ++lanesWritten)
            AddText(texts, {.lane = static_cast<uint8_t>(lanesWritten), .kind = Kind::Thread}, lanes[lanesWritten]);
        if (!texts.empty()) writer->Write(std::move(texts));
        written += events.size();
        writer->Write(std::move(events));
    }

    void WriteHeld() {
        for (Chunk& c : held) Write(std::move(c));
        held.clear();
    }

    void KeepSlow(uint32_t frame, double ms) {
        const bool slow = usualMs > 0.0 && ms > options.slowMs && ms > 1.5 * usualMs;
        usualMs         = usualMs > 0.0 ? usualMs + 0.05 * (std::min(ms, 2.0 * usualMs) - usualMs) : ms;
        held.push_back(std::move(now));
        now.clear();
        if (slow && written < kMostEvents) writeUntil = frame + kFramesAfter;
        if (frame < writeUntil) WriteHeld();
        while (held.size() > kFramesHeld) held.pop_front();
    }
};

std::atomic<bool> FrameLog::on_{false}, FrameLog::detail_{false};

FrameLog::FrameLog() : impl_(std::make_unique<Impl>()) {}

// Never destroyed: threads of pools that are static too end after it would be.
FrameLog& FrameLog::Get() {
    static FrameLog& log = *[] {
        std::atexit([] { Get().Stop(); });
        return new FrameLog;
    }();
    return log;
}

bool FrameLog::Start(const Options& options) {
    Stop();
    std::FILE* file = std::fopen(options.file.c_str(), "wb");
    if (!file) return false;
    const uint32_t head[2] = {kMagic, kVersion};
    std::fwrite(head, sizeof head, 1, file);
    std::lock_guard lock(impl_->mutex);
    impl_->options = options;
    impl_->writer  = std::make_unique<Writer>(file);
    impl_->namesWritten = impl_->lanesWritten = impl_->written = 0;
    impl_->frameStart = 0, impl_->usualMs = 0.0, impl_->writeUntil = 0;
    on_ = true, detail_ = options.detail;
    return true;
}

void FrameLog::Stop() {
    if (On() && !impl_->options.slowOnly) Memory(true);  // (of slow frames alone, what is held now is not written)
    std::unique_ptr<Writer> last;
    {
        std::lock_guard lock(impl_->mutex);
        on_ = detail_ = false;
        if (!impl_->writer) return;
        if (!impl_->options.slowOnly) impl_->Write(std::move(impl_->now));
        impl_->now.clear(), impl_->held.clear();
        last = std::move(impl_->writer);
    }
}

void FrameLog::NextFrame() {
    const uint32_t frame = ++frame_;
    if (!On()) return;
    static HeapUse was;
    const HeapUse  use = HeapUseOfThisThread();
    CountOf(frame - 1, "", "heap: allocations, main thread", static_cast<double>(use.allocations - was.allocations));
    CountOf(frame - 1, "", "heap: KB asked for, main thread", static_cast<double>(use.bytes - was.bytes) / 1e3);
    if (frame % kMemoryEvery == 0) Memory(false);
    was = HeapUseOfThisThread();
    const int64_t   at = Now();
    std::lock_guard lock(impl_->mutex);
    Impl&           m = *impl_;
    if (m.options.slowOnly && m.frameStart) m.KeepSlow(frame, static_cast<double>(at - m.frameStart) * 1e-6);
    else if (m.now.size() >= kWriteAt) m.Write(std::exchange(m.now, {}));
    m.frameStart = at;
    m.now.push_back({.start = at, .frame = frame, .lane = m.LaneOfThisThread(), .kind = Kind::Frame});
}

void FrameLog::Cpu(const char* name, int64_t from, int64_t to, int which) {
    if (!On()) return;
    std::lock_guard lock(impl_->mutex);
    const uint8_t   lane = impl_->LaneOfThisThread();
    impl_->now.push_back({.start = from,
                          .took  = Took(from, to),
                          .frame = Frame(),
                          .value = static_cast<float>(which + 1),
                          .name  = impl_->IdOf(name),
                          .lane  = lane,
                          .kind  = Kind::Cpu});
}

void FrameLog::CpuOf(uint32_t frame, const char* name, int64_t from, int64_t to) {
    if (!On()) return;
    std::lock_guard lock(impl_->mutex);
    const uint8_t   lane = impl_->LaneOfThisThread();
    impl_->now.push_back({.start = from, .took = Took(from, to), .frame = frame, .name = impl_->IdOf(name), .lane = lane, .kind = Kind::Cpu});
}

void FrameLog::Gpu(uint32_t frame, const char* pass, double ms) {
    if (!On()) return;
    std::lock_guard lock(impl_->mutex);
    impl_->now.push_back({.took = TookMs(ms), .frame = frame, .name = impl_->IdOf(pass), .kind = Kind::Gpu});
}

void FrameLog::GpuFrame(uint32_t frame, double ms) {
    if (!On()) return;
    std::lock_guard lock(impl_->mutex);
    impl_->now.push_back({.took = TookMs(ms), .frame = frame, .kind = Kind::GpuFrame});
}

void FrameLog::Count(const char* name, double value) {
    if (!On()) return;
    std::lock_guard lock(impl_->mutex);
    impl_->now.push_back({.frame = Frame(), .value = static_cast<float>(value), .name = impl_->IdOf(name), .kind = Kind::Count});
}

void FrameLog::CountOf(uint32_t frame, const std::string& owner, const char* name, double value) {
    if (!On()) return;
    std::lock_guard lock(impl_->mutex);
    const uint32_t  whose = owner.empty() ? 0u : impl_->IdOfText(owner) + 1u;
    impl_->now.push_back({.took = whose, .frame = frame, .value = static_cast<float>(value), .name = impl_->IdOf(name), .kind = Kind::Count});
}

void FrameLog::Note(const std::string& what, double value) {
    if (!On()) return;
    std::lock_guard lock(impl_->mutex);
    const uint8_t   lane = impl_->LaneOfThisThread();
    impl_->now.push_back(
        {.start = Now(), .frame = Frame(), .value = static_cast<float>(value), .name = impl_->IdOfText(what), .lane = lane, .kind = Kind::Note});
}

void FrameLog::HeapOf(const char* scope, const HeapUse& from) {
    const HeapUse to = HeapUseOfThisThread();
    if (to.allocations != from.allocations) CountOf(Frame(), scope, "heap: allocations", static_cast<double>(to.allocations - from.allocations));
}

// Who holds the memory now. The graphics backend's: vkgl::LogMemory.
void FrameLog::Memory(bool last) {
    Count("RAM: MB of the process", ProcessMegabytes());
    vkgl::LogMemory(last);
    if (!last) return;
    constexpr size_t kMost = 60;
    for (const HeapHolder& h : HeapHolders(kMost)) {
        CountOf(Frame(), h.name, "RAM: MB held", static_cast<double>(h.bytes) / 1e6);
        CountOf(Frame(), h.name, "RAM: blocks held", static_cast<double>(h.allocations));
    }
}

void FrameLog::NameThread(const std::string& name) {
    std::lock_guard lock(impl_->mutex);
    impl_->LaneOfThisThread(name);
}

void FrameLog::LeaveLane(int lane) {
    std::lock_guard lock(impl_->mutex);
    impl_->lanesFree.push_back(lane);
}

}  // namespace se::perf
