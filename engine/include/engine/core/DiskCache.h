#pragma once
/**
 * DiskCache - data worked out from source files, kept on disk so that the next load reads it
 * instead of working it out again: decoded images with their mip levels, a mesh's levels of
 * detail, linked shader programs.
 *
 * An entry is found by its kind (a short name, a folder of its own: "texture", "meshlod") and a
 * 64-bit key: a hash of everything the data depends on (the source's bytes, the options, the
 * format's version). Changing any of them gives another key, so a stale entry is never asked
 * for again; Prune clears out the old ones.
 *
 * Every file starts with a header (magic, kind, version, key, size, a checksum of the rest). A
 * file that does not match it, cut short or changed, is a miss and is deleted: never data.
 * A file is written whole under a temporary name and then renamed into place, so a crash or two
 * programs writing at once never leave half of one behind.
 *
 * Open maps the file into memory (no copy: what the GPU is given can come straight from it).
 *
 * Where: SE_CACHE_DIR, else "saved/cache" in the open project, else "cache/derived" under the
 * working directory. SE_CACHE=0 turns it off
 * (every read a miss, nothing written); SE_CACHE=refresh reads nothing and writes everything.
 */
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <type_traits>
#include <vector>

namespace se {

// XXH64 (Yann Collet's xxHash, 64-bit), written from its description: fast, and good enough to
// tell sources apart.
uint64_t Hash64(const void* data, size_t size, uint64_t seed = 0);

// A key made of many things, one after another.
class Hasher {
   public:
    Hasher& Add(const void* data, size_t size) {
        h_ = Hash64(data, size, h_ ^ (size * 0x9E3779B97F4A7C15ULL));
        return *this;
    }
    template <class T>
    Hasher& Pod(const T& v) {
        static_assert(std::is_trivially_copyable_v<T>);
        return Add(&v, sizeof(T));
    }
    Hasher& Str(const std::string& s) { return Add(s.data(), s.size()); }
    template <class T>
    Hasher& Vec(const std::vector<T>& v) {
        static_assert(std::is_trivially_copyable_v<T>);
        return Add(v.data(), v.size() * sizeof(T));
    }
    uint64_t Value() const { return h_; }

   private:
    uint64_t h_ = 0x5345434143484531ULL;
};

// An entry's bytes, mapped (or read) from its file; empty on a miss.
class CacheBlob {
   public:
    CacheBlob() = default;
    ~CacheBlob();
    CacheBlob(CacheBlob&& o) noexcept { *this = std::move(o); }
    CacheBlob& operator=(CacheBlob&& o) noexcept;
    CacheBlob(const CacheBlob&)            = delete;
    CacheBlob& operator=(const CacheBlob&) = delete;

    const uint8_t* Data() const { return data_; }
    size_t         Size() const { return size_; }
    explicit       operator bool() const { return data_ != nullptr; }

   private:
    friend class DiskCache;
    void                 Release();
    const uint8_t*       data_ = nullptr;  // the payload (after the header)
    size_t               size_ = 0;
    void*                view_ = nullptr;  // the mapping's view, or nullptr
    std::vector<uint8_t> owned_;           // where the file was read, when it could not be mapped
};

class DiskCache {
   public:
    enum class Mode { On, Off, Refresh };
    struct Stats {
        uint64_t hits = 0, misses = 0, rejected = 0, writes = 0;
        uint64_t bytesRead = 0, bytesWritten = 0;
        uint64_t results = 0, digest = 0;  // what Tally was given
    };

    static Mode                  GetMode();
    static void                  SetMode(Mode mode);  // (tests; otherwise from SE_CACHE)
    static std::filesystem::path Dir();
    static void                  SetDir(const std::filesystem::path& dir);  // (tests)
    static std::filesystem::path PathFor(const char* kind, uint32_t version, uint64_t key);

    static CacheBlob Open(const char* kind, uint32_t version, uint64_t key);
    // Packaged data has the same checksum and layout. Never remove a bad entry from a game's assets.
    static CacheBlob OpenFile(const std::filesystem::path& path, const char* kind, uint32_t version, uint64_t key, bool readOnly = true);
    static bool      Read(const char* kind, uint32_t version, uint64_t key, std::vector<uint8_t>& out);
    static bool      Write(const char* kind, uint32_t version, uint64_t key, const void* data, size_t size);

    // The hash of a file's bytes (kept in the cache's folder by its path, size and time of last writing: a
    // file that has not changed is not read again, in this run or the next). False if it cannot be read.
    static bool FileHash(const std::string& path, uint64_t& hash);

    // Deletes the files least recently written until the cache holds no more than `maxBytes`.
    static void Prune(uint64_t maxBytes);

    // One result given out by a user of the cache, read or worked out, added to the run's digest
    // (the sum of the hashes of all of them, in any order). A load with the cache must end with
    // the digest of the same load without it (SE_CACHE=0): else the cache gave something other
    // than what would have been worked out.
    static void Tally(const void* data, size_t size);

    static Stats GetStats();
    static void  ResetStats();
};

// Writing and reading an entry's bytes, field by field.
class BlobWriter {
   public:
    template <class T>
    void Pod(const T& v) {
        static_assert(std::is_trivially_copyable_v<T>);
        Bytes(&v, sizeof(T));
    }
    template <class T>
    void Vec(const std::vector<T>& v) {
        static_assert(std::is_trivially_copyable_v<T>);
        Pod(static_cast<uint64_t>(v.size()));
        Bytes(v.data(), v.size() * sizeof(T));
    }
    void Str(const std::string& s) {
        Pod(static_cast<uint64_t>(s.size()));
        Bytes(s.data(), s.size());
    }
    void Bytes(const void* p, size_t n) {
        if (n == 0) return;
        const size_t at = bytes.size();
        bytes.resize(at + n);
        std::memcpy(bytes.data() + at, p, n);
    }
    std::vector<uint8_t> bytes;
};

class BlobReader {
   public:
    BlobReader(const uint8_t* data, size_t size) : p_(data), end_(data + size) {}
    template <class T>
    bool Pod(T& v) {
        static_assert(std::is_trivially_copyable_v<T>);
        return Bytes(&v, sizeof(T));
    }
    template <class T>
    bool Vec(std::vector<T>& v) {
        static_assert(std::is_trivially_copyable_v<T>);
        uint64_t n = 0;
        if (!Pod(n) || n > static_cast<uint64_t>(end_ - p_) / (sizeof(T) ? sizeof(T) : 1)) return ok_ = false;
        v.resize(static_cast<size_t>(n));
        return Bytes(v.data(), v.size() * sizeof(T));
    }
    bool Str(std::string& s) {
        uint64_t n = 0;
        if (!Pod(n) || n > static_cast<uint64_t>(end_ - p_)) return ok_ = false;
        s.assign(reinterpret_cast<const char*>(p_), static_cast<size_t>(n));
        p_ += n;
        return true;
    }
    bool Bytes(void* out, size_t n) {
        if (!ok_ || n > static_cast<size_t>(end_ - p_)) return ok_ = false;
        if (n) std::memcpy(out, p_, n);
        p_ += n;
        return true;
    }
    // A view of the next `n` bytes, without copying them.
    const uint8_t* Skip(size_t n) {
        if (!ok_ || n > static_cast<size_t>(end_ - p_)) return (ok_ = false), nullptr;
        const uint8_t* at = p_;
        p_ += n;
        return at;
    }
    bool Ok() const { return ok_; }
    bool AtEnd() const { return ok_ && p_ == end_; }

   private:
    const uint8_t* p_;
    const uint8_t* end_;
    bool           ok_ = true;
};

}  // namespace se
