#pragma once

#include "core/iso_fs.h"

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace encarta {

struct M12StreamInfo {
    std::string name;       // Original case name inside the M12 archive
    uint32_t file_offset;   // Offset of 9-byte FileHeader inside the M12 file
    uint32_t reserved_size;
    uint32_t used_size;     // Actual stream payload size
    uint8_t flags;
};

struct M12BTreeHeader {
    uint16_t magic = 0;         // 0x293B
    uint16_t flags = 0;
    uint16_t page_size = 0;
    char structure[16]{};
    uint16_t must_be_zero = 0;
    uint16_t page_splits = 0;
    uint16_t root_page = 0;
    int16_t must_be_neg1 = -1;
    uint16_t total_pages = 0;
    uint16_t n_levels = 0;
    uint32_t total_entries = 0;
};

// Reader for Microsoft Multimedia Viewer 2.0 (.M12 / MVFS) archives backed by IsoFilesystem.
class M12Archive {
public:
    M12Archive() = default;

    bool open(const IsoFilesystem& fs, const std::string& iso_path);
    void close();

    bool is_open() const { return open_; }
    const std::string& iso_path() const { return iso_path_; }
    size_t entry_count() const { return entries_.size(); }

    bool has_stream(const std::string& name) const;
    const M12StreamInfo* find_stream(const std::string& name) const;
    std::vector<std::string> list_streams(const std::string& suffix_filter = "") const;

    bool read_stream(const std::string& name, std::vector<uint8_t>& out) const;
    bool read_stream_range(const std::string& name, uint32_t offset, uint32_t length, std::vector<uint8_t>& out) const;
    bool read_stream_range(const M12StreamInfo& info, uint32_t offset, uint32_t length, void* dst) const;

    // Static helpers for MV2 internal B-Trees and LZ77 topic blocks
    static bool parse_btree_header(const uint8_t* data, size_t size, M12BTreeHeader& hdr);
    // Iterates every leaf page in order; callback receives (page_bytes, page_size, num_entries).
    static bool walk_btree_leaves(
        const uint8_t* data,
        size_t size,
        const std::function<bool(const uint8_t* payload, size_t payload_len, uint16_t n_entries)>& cb);

    // WinHelp / MV2 LZ77 block decompressor
    static void lz77_decompress(const uint8_t* src, size_t src_len, std::vector<uint8_t>& out);

private:
    static std::string to_upper(const std::string& s);

    const IsoFilesystem* fs_ = nullptr;
    std::string iso_path_;
    bool open_ = false;
    uint32_t file_size_ = 0;

    std::unordered_map<std::string, M12StreamInfo> entries_;
};

} // namespace encarta
