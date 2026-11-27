#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace encarta {

struct IsoFileEntry {
    std::string path;       // Normalized uppercase forward-slash path, e.g. "ENCYC95/ENCARTA.M12"
    uint32_t lba = 0;       // Starting logical block address (ISO mode)
    uint32_t size = 0;      // File size in bytes
    bool is_directory = false;
};

// Direct ISO 9660 reader with transparent extracted-directory fallback.
// Supports zero-copy ranged reads so 250MB+ M12 archives never need to be loaded into RAM.
class IsoFilesystem {
public:
    IsoFilesystem() = default;
    ~IsoFilesystem() { close(); }

    IsoFilesystem(const IsoFilesystem&) = delete;
    IsoFilesystem& operator=(const IsoFilesystem&) = delete;

    // Opens either an .iso image file or an extracted root directory.
    bool open(const std::filesystem::path& path);
    void close();

    bool is_open() const { return open_; }
    bool is_iso_mode() const { return iso_mode_; }
    const std::string& volume_id() const { return volume_id_; }
    const std::filesystem::path& source_path() const { return source_path_; }

    // Case-insensitive lookup (slashes normalized to '/').
    bool exists(const std::string& path) const;
    std::optional<IsoFileEntry> stat(const std::string& path) const;
    std::vector<std::string> list_files(const std::string& prefix = "") const;

    // Read full file or a byte range from a file inside the ISO/directory.
    bool read_file(const std::string& path, std::vector<uint8_t>& out) const;
    bool read_range(const std::string& path, uint64_t offset, size_t length, void* dst) const;
    bool read_range(const std::string& path, uint64_t offset, size_t length, std::vector<uint8_t>& out) const;

    static std::string normalize_path(const std::string& p);

private:
    bool open_iso(const std::filesystem::path& iso_path);
    bool open_directory(const std::filesystem::path& dir_path);
    void walk_iso_dir(uint32_t lba, uint32_t size, const std::string& prefix);

    bool open_ = false;
    bool iso_mode_ = false;
    std::filesystem::path source_path_;
    std::string volume_id_;
    uint16_t block_size_ = 2048;

    mutable std::mutex io_mutex_;
    mutable std::ifstream iso_stream_;
    std::unordered_map<std::string, IsoFileEntry> entries_;
    std::unordered_map<std::string, std::filesystem::path> dir_paths_;
};

} // namespace encarta
