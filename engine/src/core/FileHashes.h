#pragma once
// The hash of each file read so far, by its path, size and time of last writing, kept from one run to the next in a list in the
// cache's folder: sources that have not changed are then not read just to learn that.
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>

namespace se {

class FileHashes {
   public:
    struct Stamp {
        uint64_t path = 0, size = 0;
        int64_t  time = 0;
    };
    static std::optional<Stamp> StampOf(const std::string& path);  // none: no such file

    void                    Open(const std::filesystem::path& list);  // forgets what it knew; a list not there yet is an empty one
    std::optional<uint64_t> Find(const Stamp& stamp) const;
    void                    Add(const Stamp& stamp, uint64_t hash);

   private:
    struct Entry {
        Stamp    stamp;
        uint64_t hash = 0;
        uint64_t check = 0;  // of the rest: two programs may write at once
        uint64_t Sum() const;
    };
    static_assert(sizeof(Entry) == 40);
    std::filesystem::path               list_;
    std::unordered_map<uint64_t, Entry> known_;  // by the path's hash
};

}  // namespace se
