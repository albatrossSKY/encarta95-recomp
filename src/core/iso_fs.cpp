#include "core/iso_fs.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace encarta {

namespace {
inline uint16_t rd_u16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
inline uint32_t rd_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}
} // namespace

std::string IsoFilesystem::normalize_path(const std::string& p) {
    std::string out;
    out.reserve(p.size());
    for (char c : p) {
        if (c == '\\') c = '/';
        if (c == '/' && (out.empty() || out.back() == '/')) continue;
        out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    while (!out.empty() && out.back() == '/') out.pop_back();
    // Strip ISO ";1" version suffix if present
    auto semi = out.find(';');
    if (semi != std::string::npos) out.resize(semi);
    return out;
}

bool IsoFilesystem::open(const std::filesystem::path& path) {
    close();
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec)) {
        return open_directory(path);
    }
    if (std::filesystem::is_regular_file(path, ec)) {
        return open_iso(path);
    }
    return false;
}

void IsoFilesystem::close() {
    std::lock_guard<std::mutex> lock(io_mutex_);
    if (iso_stream_.is_open()) iso_stream_.close();
    entries_.clear();
    dir_paths_.clear();
    volume_id_.clear();
    source_path_.clear();
    open_ = false;
    iso_mode_ = false;
}

bool IsoFilesystem::open_iso(const std::filesystem::path& iso_path) {
    iso_stream_.open(iso_path, std::ios::binary);
    if (!iso_stream_.is_open()) return false;

    // Search Primary Volume Descriptor starting at sector 16
    uint8_t pvd[2048]{};
    bool found_pvd = false;
    for (int sec = 16; sec < 32; ++sec) {
        iso_stream_.seekg(static_cast<std::streamoff>(sec) * 2048, std::ios::beg);
        iso_stream_.read(reinterpret_cast<char*>(pvd), 2048);
        if (!iso_stream_) break;
        if (std::memcmp(pvd + 1, "CD001", 5) != 0) break;
        if (pvd[0] == 1) {
            found_pvd = true;
            break;
        }
        if (pvd[0] == 255) break;
    }
    if (!found_pvd) {
        iso_stream_.close();
        return false;
    }

    // Extract Volume ID (bytes 40..71)
    std::string vid(reinterpret_cast<const char*>(pvd + 40), 32);
    while (!vid.empty() && (vid.back() == ' ' || vid.back() == '\0')) vid.pop_back();
    volume_id_ = vid;

    block_size_ = rd_u16(pvd + 128);
    if (block_size_ == 0) block_size_ = 2048;

    const uint8_t* root = pvd + 156;
    uint32_t root_lba = rd_u32(root + 2);
    uint32_t root_len = rd_u32(root + 10);

    source_path_ = iso_path;
    iso_mode_ = true;
    walk_iso_dir(root_lba, root_len, "");
    open_ = true;
    return true;
}

void IsoFilesystem::walk_iso_dir(uint32_t lba, uint32_t size, const std::string& prefix) {
    std::vector<uint8_t> data(size);
    iso_stream_.seekg(static_cast<std::streamoff>(lba) * block_size_, std::ios::beg);
    iso_stream_.read(reinterpret_cast<char*>(data.data()), size);
    if (!iso_stream_) return;

    size_t pos = 0;
    while (pos < data.size()) {
        uint8_t rec_len = data[pos];
        if (rec_len == 0) {
            // Advance to next sector boundary
            pos = ((pos / block_size_) + 1) * block_size_;
            continue;
        }
        if (pos + rec_len > data.size() || rec_len < 34) break;
        const uint8_t* rec = data.data() + pos;
        pos += rec_len;

        uint32_t ext_lba = rd_u32(rec + 2);
        uint32_t ext_len = rd_u32(rec + 10);
        uint8_t flags = rec[25];
        uint8_t name_len = rec[32];
        if (name_len == 0 || 33 + name_len > rec_len) continue;

        // Skip "." (0x00) and ".." (0x01)
        if (name_len == 1 && (rec[33] == 0x00 || rec[33] == 0x01)) continue;

        std::string raw_name(reinterpret_cast<const char*>(rec + 33), name_len);
        auto semi = raw_name.find(';');
        if (semi != std::string::npos) raw_name.resize(semi);
        // Strip trailing dot if ISO 9660 emitted one for extensionless files
        if (!raw_name.empty() && raw_name.back() == '.') raw_name.pop_back();

        std::string full = prefix.empty() ? raw_name : (prefix + "/" + raw_name);
        std::string norm = normalize_path(full);

        bool is_dir = (flags & 0x02) != 0;
        IsoFileEntry entry;
        entry.path = norm;
        entry.lba = ext_lba;
        entry.size = ext_len;
        entry.is_directory = is_dir;
        entries_[norm] = entry;

        if (is_dir) {
            walk_iso_dir(ext_lba, ext_len, norm);
        }
    }
}

bool IsoFilesystem::open_directory(const std::filesystem::path& dir_path) {
    std::error_code ec;
    source_path_ = dir_path;
    volume_id_ = dir_path.filename().string();
    iso_mode_ = false;

    for (auto it = std::filesystem::recursive_directory_iterator(dir_path, ec);
         it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) break;
        auto rel = std::filesystem::relative(it->path(), dir_path, ec);
        if (ec) continue;
        std::string norm = normalize_path(rel.generic_string());
        IsoFileEntry entry;
        entry.path = norm;
        entry.is_directory = it->is_directory(ec);
        entry.size = entry.is_directory ? 0 : static_cast<uint32_t>(it->file_size(ec));
        entries_[norm] = entry;
        dir_paths_[norm] = it->path();
    }
    open_ = !entries_.empty();
    return open_;
}

bool IsoFilesystem::exists(const std::string& path) const {
    return entries_.find(normalize_path(path)) != entries_.end();
}

std::optional<IsoFileEntry> IsoFilesystem::stat(const std::string& path) const {
    auto it = entries_.find(normalize_path(path));
    if (it == entries_.end()) return std::nullopt;
    return it->second;
}

std::vector<std::string> IsoFilesystem::list_files(const std::string& prefix) const {
    std::string norm_pref = normalize_path(prefix);
    std::vector<std::string> result;
    for (const auto& [k, v] : entries_) {
        if (v.is_directory) continue;
        if (norm_pref.empty() || k.rfind(norm_pref, 0) == 0) {
            result.push_back(k);
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

bool IsoFilesystem::read_file(const std::string& path, std::vector<uint8_t>& out) const {
    auto st = stat(path);
    if (!st || st->is_directory) return false;
    return read_range(path, 0, st->size, out);
}

bool IsoFilesystem::read_range(const std::string& path, uint64_t offset, size_t length, std::vector<uint8_t>& out) const {
    auto st = stat(path);
    if (!st || st->is_directory) return false;
    if (offset >= st->size) {
        out.clear();
        return true;
    }
    size_t to_read = static_cast<size_t>(std::min<uint64_t>(length, st->size - offset));
    out.resize(to_read);
    if (to_read == 0) return true;
    return read_range(path, offset, to_read, out.data());
}

bool IsoFilesystem::read_range(const std::string& path, uint64_t offset, size_t length, void* dst) const {
    auto norm = normalize_path(path);
    auto it = entries_.find(norm);
    if (it == entries_.end() || it->second.is_directory) return false;
    const auto& entry = it->second;
    if (offset + length > entry.size) return false;
    if (length == 0) return true;

    std::lock_guard<std::mutex> lock(io_mutex_);
    if (iso_mode_) {
        uint64_t abs_off = static_cast<uint64_t>(entry.lba) * block_size_ + offset;
        iso_stream_.clear();
        iso_stream_.seekg(static_cast<std::streamoff>(abs_off), std::ios::beg);
        iso_stream_.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(length));
        return static_cast<size_t>(iso_stream_.gcount()) == length;
    } else {
        auto pit = dir_paths_.find(norm);
        if (pit == dir_paths_.end()) return false;
        std::ifstream f(pit->second, std::ios::binary);
        if (!f.is_open()) return false;
        f.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
        f.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(length));
        return static_cast<size_t>(f.gcount()) == length;
    }
}

} // namespace encarta
