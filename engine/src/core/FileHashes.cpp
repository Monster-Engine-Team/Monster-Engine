#include "FileHashes.h"

#include <fstream>

#include "engine/core/DiskCache.h"

namespace se {

namespace fs = std::filesystem;

uint64_t FileHashes::Entry::Sum() const { return Hasher().Pod(stamp).Pod(hash).Value(); }

std::optional<FileHashes::Stamp> FileHashes::StampOf(const std::string& path) {
    std::error_code ec;
    Stamp           stamp;
    stamp.size = fs::file_size(path, ec);
    if (ec) return std::nullopt;
    stamp.time = fs::last_write_time(path, ec).time_since_epoch().count();
    if (ec) return std::nullopt;
    // (Its own characters: string() throws for a folder whose name the code page cannot write.)
    const fs::path whole = fs::absolute(path, ec).lexically_normal();
    stamp.path = Hasher().Add(whole.c_str(), whole.native().size() * sizeof(fs::path::value_type)).Value();
    return stamp;
}

void FileHashes::Open(const fs::path& list) {
    known_.clear();
    list_ = list;
    std::error_code ec;
    if (list.empty() || !fs::exists(list, ec)) return;
    if (fs::file_size(list, ec) % sizeof(Entry) != 0) {  // cut short: what comes after would be read askew
        fs::remove(list, ec);
        return;
    }
    std::ifstream in(list, std::ios::binary);
    for (Entry e; in.read(reinterpret_cast<char*>(&e), sizeof e);)
        if (e.check == e.Sum()) known_[e.stamp.path] = e;
}

std::optional<uint64_t> FileHashes::Find(const Stamp& stamp) const {
    const auto it = known_.find(stamp.path);
    if (it == known_.end() || it->second.stamp.size != stamp.size || it->second.stamp.time != stamp.time) return std::nullopt;
    return it->second.hash;
}

void FileHashes::Add(const Stamp& stamp, uint64_t hash) {
    Entry e{stamp, hash};
    e.check             = e.Sum();
    known_[stamp.path] = e;
    if (list_.empty()) return;
    std::error_code ec;
    fs::create_directories(list_.parent_path(), ec);
    std::ofstream(list_, std::ios::binary | std::ios::app).write(reinterpret_cast<const char*>(&e), sizeof e);
}

}  // namespace se
