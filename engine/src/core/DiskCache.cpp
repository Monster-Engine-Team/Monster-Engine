#include "engine/core/DiskCache.h"
#include "engine/core/Project.h"

#include "FileHashes.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace se {

namespace fs = std::filesystem;

// --- XXH64 ---------------------------------------------------------------------------------------

namespace {

constexpr uint64_t kP1 = 0x9E3779B185EBCA87ULL, kP2 = 0xC2B2AE3D27D4EB4FULL, kP3 = 0x165667B19E3779F9ULL, kP4 = 0x85EBCA77C2B2AE63ULL,
                   kP5 = 0x27D4EB2F165667C5ULL;

inline uint64_t Rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
inline uint64_t Read64(const uint8_t* p) {
    uint64_t v;
    std::memcpy(&v, p, 8);
    return v;
}
inline uint32_t Read32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
inline uint64_t Round(uint64_t acc, uint64_t input) { return Rotl(acc + input * kP2, 31) * kP1; }
inline uint64_t Merge(uint64_t acc, uint64_t val) { return (acc ^ Round(0, val)) * kP1 + kP4; }

}  // namespace

uint64_t Hash64(const void* data, size_t size, uint64_t seed) {
    const uint8_t*       p   = static_cast<const uint8_t*>(data);
    const uint8_t* const end = p + size;
    uint64_t             h;
    if (size >= 32) {
        const uint8_t* const limit = end - 32;
        uint64_t             v1 = seed + kP1 + kP2, v2 = seed + kP2, v3 = seed, v4 = seed - kP1;
        do {
            v1 = Round(v1, Read64(p)), v2 = Round(v2, Read64(p + 8)), v3 = Round(v3, Read64(p + 16)), v4 = Round(v4, Read64(p + 24));
            p += 32;
        } while (p <= limit);
        h = Rotl(v1, 1) + Rotl(v2, 7) + Rotl(v3, 12) + Rotl(v4, 18);
        h = Merge(h, v1), h = Merge(h, v2), h = Merge(h, v3), h = Merge(h, v4);
    } else {
        h = seed + kP5;
    }
    h += static_cast<uint64_t>(size);
    for (; p + 8 <= end; p += 8) h = Rotl(h ^ Round(0, Read64(p)), 27) * kP1 + kP4;
    if (p + 4 <= end) h = Rotl(h ^ (static_cast<uint64_t>(Read32(p)) * kP1), 23) * kP2 + kP3, p += 4;
    for (; p < end; ++p) h = Rotl(h ^ (*p * kP5), 11) * kP1;
    h ^= h >> 33, h *= kP2, h ^= h >> 29, h *= kP3, h ^= h >> 32;
    return h;
}

// --- The cache -----------------------------------------------------------------------------------

namespace {

constexpr char     kMagic[4]  = {'S', 'E', 'C', '1'};
constexpr uint32_t kFormat    = 1;  // the header's own layout

struct Header {
    char     magic[4];
    uint32_t format;
    char     kind[16];
    uint32_t version;
    uint32_t pad;
    uint64_t key;
    uint64_t size;
    uint64_t checksum;  // Hash64 of the payload
    uint64_t reserved;
};
static_assert(sizeof(Header) == 64);

struct State {
    std::mutex            lock;
    bool                  modeRead = false, dirRead = false;
    DiskCache::Mode       mode     = DiskCache::Mode::On;
    fs::path              dir;
    std::atomic<uint64_t> hits{0}, misses{0}, rejected{0}, writes{0}, bytesRead{0}, bytesWritten{0};
    std::atomic<uint64_t> results{0}, digest{0};
    std::atomic<uint64_t> tempCount{0};
    FileHashes            hashes;
    bool                  hashesOpen = false;
};

State& S() {
    static State s;
    return s;
}

std::string Env(const char* name) {
#ifdef _WIN32
    char*  value = nullptr;
    size_t len   = 0;
    if (_dupenv_s(&value, &len, name) != 0 || !value) return {};
    std::string out(value);
    std::free(value);
    return out;
#else
    const char* v = std::getenv(name);
    return v ? v : "";
#endif
}

void FillHeader(Header& h, const char* kind, uint32_t version, uint64_t key, uint64_t size, uint64_t checksum) {
    std::memset(&h, 0, sizeof(h));
    std::memcpy(h.magic, kMagic, 4);
    h.format = kFormat;
    std::strncpy(h.kind, kind, sizeof(h.kind) - 1);
    h.version  = version;
    h.key      = key;
    h.size     = size;
    h.checksum = checksum;
}

bool Matches(const Header& h, const char* kind, uint32_t version, uint64_t key, uint64_t fileSize) {
    Header want;
    FillHeader(want, kind, version, key, 0, 0);
    return std::memcmp(h.magic, kMagic, 4) == 0 && h.format == kFormat && std::memcmp(h.kind, want.kind, sizeof(h.kind)) == 0 && h.version == version &&
           h.key == key && h.size == fileSize - sizeof(Header);
}

}  // namespace

CacheBlob::~CacheBlob() { Release(); }

CacheBlob& CacheBlob::operator=(CacheBlob&& o) noexcept {
    if (this != &o) {
        Release();
        data_ = o.data_, size_ = o.size_, view_ = o.view_, owned_ = std::move(o.owned_);
        if (!view_ && data_) data_ = owned_.data() + sizeof(Header);
        o.data_ = nullptr, o.size_ = 0, o.view_ = nullptr;
    }
    return *this;
}

void CacheBlob::Release() {
#ifdef _WIN32
    if (view_) UnmapViewOfFile(view_);
#endif
    view_ = nullptr, data_ = nullptr, size_ = 0;
    owned_.clear();
    owned_.shrink_to_fit();
}

DiskCache::Mode DiskCache::GetMode() {
    State&                      s = S();
    std::lock_guard<std::mutex> g(s.lock);
    if (!s.modeRead) {
        const std::string m = Env("SE_CACHE");
        s.mode              = m == "0" || m == "off" ? Mode::Off : m == "refresh" ? Mode::Refresh : Mode::On;
        s.modeRead          = true;
    }
    return s.mode;
}

void DiskCache::SetMode(Mode mode) {
    State&                      s = S();
    std::lock_guard<std::mutex> g(s.lock);
    s.mode = mode, s.modeRead = true, s.hashesOpen = false;
}

fs::path DiskCache::Dir() {
    State&                      s = S();
    std::lock_guard<std::mutex> g(s.lock);
    if (!s.dirRead) {
        const std::string d = Env("SE_CACHE_DIR");
        s.dir               = !d.empty() ? fs::path(d) : Project::IsOpen() ? Project::SavedDir() / "cache" : fs::path("cache") / "derived";
        s.dirRead           = true;
    }
    return s.dir;
}

void DiskCache::SetDir(const fs::path& dir) {
    State&                      s = S();
    std::lock_guard<std::mutex> g(s.lock);
    s.dir = dir, s.dirRead = true, s.hashesOpen = false;
}

fs::path DiskCache::PathFor(const char* kind, uint32_t version, uint64_t key) {
    char name[40];
    std::snprintf(name, sizeof name, "%016llx_v%u.bin", static_cast<unsigned long long>(key), version);
    return Dir() / kind / name;
}

CacheBlob DiskCache::Open(const char* kind, uint32_t version, uint64_t key) {
    CacheBlob blob;
    State&    s = S();
    if (GetMode() != Mode::On) {
        ++s.misses;
        return blob;
    }
    return OpenFile(PathFor(kind, version, key), kind, version, key, false);
}

CacheBlob DiskCache::OpenFile(const fs::path& path, const char* kind, uint32_t version, uint64_t key, bool readOnly) {
    CacheBlob blob;
    State& s = S();
    std::error_code ec;
    const uintmax_t fileSize = fs::file_size(path, ec);
    if (ec || fileSize < sizeof(Header)) {
        if (!readOnly && !ec) fs::remove(path, ec);  // (too short to be anything)
        ++s.misses;
        return blob;
    }
    const uint8_t* bytes = nullptr;
#ifdef _WIN32
    {
        HANDLE file = CreateFileW(path.wstring().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
            if (mapping) {
                blob.view_ = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
                CloseHandle(mapping);
            }
            CloseHandle(file);
        }
        bytes = static_cast<const uint8_t*>(blob.view_);
    }
#endif
    if (!bytes) {
        std::ifstream in(path, std::ios::binary);
        if (in) {
            blob.owned_.resize(static_cast<size_t>(fileSize));
            if (in.read(reinterpret_cast<char*>(blob.owned_.data()), static_cast<std::streamsize>(fileSize))) bytes = blob.owned_.data();
        }
    }
    if (!bytes) {
        blob.Release();
        ++s.misses;
        return blob;
    }
    Header h;
    std::memcpy(&h, bytes, sizeof(h));
    const uint8_t* payload = bytes + sizeof(Header);
    const size_t   size    = static_cast<size_t>(fileSize - sizeof(Header));
    if (!Matches(h, kind, version, key, fileSize) || Hash64(payload, size) != h.checksum) {
        blob.Release();
        if (!readOnly) fs::remove(path, ec);  // a bad file is never read again
        ++s.rejected, ++s.misses;
        return blob;
    }
    blob.data_ = payload, blob.size_ = size;
    ++s.hits;
    s.bytesRead += fileSize;
    return blob;
}

bool DiskCache::Read(const char* kind, uint32_t version, uint64_t key, std::vector<uint8_t>& out) {
    CacheBlob b = Open(kind, version, key);
    if (!b) return false;
    out.assign(b.Data(), b.Data() + b.Size());
    return true;
}

bool DiskCache::Write(const char* kind, uint32_t version, uint64_t key, const void* data, size_t size) {
    if (GetMode() == Mode::Off) return false;
    State&          s    = S();
    const fs::path  path = PathFor(kind, version, key);
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) return false;
    std::ostringstream tempName;
    tempName << path.filename().string() << ".tmp" << std::hash<std::thread::id>()(std::this_thread::get_id()) << "_" << ++s.tempCount;
#ifdef _WIN32
    tempName << "_" << GetCurrentProcessId();
#endif
    const fs::path temp = path.parent_path() / tempName.str();
    {
        Header h;
        FillHeader(h, kind, version, key, size, Hash64(data, size));
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(reinterpret_cast<const char*>(&h), sizeof(h));
        if (size) out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
        out.close();
        if (!out) {
            fs::remove(temp, ec);
            return false;
        }
    }
    // Into place in one step. (Another program may hold the old file open: then it stays, and
    // what it holds is the same data.)
    fs::rename(temp, path, ec);
    if (ec) {
        fs::remove(temp, ec);
        return false;
    }
    ++s.writes;
    s.bytesWritten += sizeof(Header) + size;
    return true;
}

bool DiskCache::FileHash(const std::string& path, uint64_t& hash) {
    const auto stamp = FileHashes::StampOf(path);
    if (!stamp) return false;
    State& s = S();
    {
        const fs::path              list = GetMode() == Mode::On ? Dir() / "file_hashes_v2.bin" : fs::path();
        std::lock_guard<std::mutex> g(s.lock);
        if (!s.hashesOpen) s.hashes.Open(list), s.hashesOpen = true;
        if (const auto known = s.hashes.Find(*stamp)) return hash = *known, true;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::vector<uint8_t> bytes(static_cast<size_t>(stamp->size));
    if (!bytes.empty() && !in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) return false;
    hash = Hasher().Add(bytes.data(), bytes.size()).Value();
    std::lock_guard<std::mutex> g(s.lock);
    s.hashes.Add(*stamp, hash);
    return true;
}

void DiskCache::Prune(uint64_t maxBytes) {
    std::error_code ec;
    const fs::path  dir = Dir();
    if (!fs::exists(dir, ec)) return;
    struct Entry {
        fs::path           path;
        uintmax_t          size;
        fs::file_time_type time;
    };
    std::vector<Entry> all;
    uint64_t           total = 0;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        Entry e{it->path(), it->file_size(ec), it->last_write_time(ec)};
        if (ec) continue;
        total += e.size;
        all.push_back(std::move(e));
    }
    if (total <= maxBytes) return;
    std::sort(all.begin(), all.end(), [](const Entry& a, const Entry& b) { return a.time < b.time; });
    for (const Entry& e : all) {
        if (total <= maxBytes) break;
        if (fs::remove(e.path, ec)) total -= e.size;
    }
}

void DiskCache::Tally(const void* data, size_t size) {
    State& s = S();
    s.results.fetch_add(1);
    s.digest.fetch_add(Hash64(data, size));
}

DiskCache::Stats DiskCache::GetStats() {
    State& s = S();
    Stats  out;
    out.hits = s.hits, out.misses = s.misses, out.rejected = s.rejected, out.writes = s.writes;
    out.bytesRead = s.bytesRead, out.bytesWritten = s.bytesWritten;
    out.results = s.results, out.digest = s.digest;
    return out;
}

void DiskCache::ResetStats() {
    State& s = S();
    s.hits = s.misses = s.rejected = s.writes = s.bytesRead = s.bytesWritten = 0;
    s.results = s.digest = 0;
}

}  // namespace se
