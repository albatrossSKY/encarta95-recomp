#include "core/m12_archive.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace encarta {

namespace {
inline uint16_t rd_u16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
inline int16_t rd_i16(const uint8_t* p) {
    return static_cast<int16_t>(rd_u16(p));
}
inline uint32_t rd_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}
} // namespace

std::string M12Archive::to_upper(const std::string& s) {
    std::string r;
    r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    return r;
}

bool M12Archive::parse_btree_header(const uint8_t* data, size_t size, M12BTreeHeader& hdr) {
    if (!data || size < 38) return false;
    hdr.magic = rd_u16(data + 0);
    if (hdr.magic != 0x293B) return false;
    hdr.flags = rd_u16(data + 2);
    hdr.page_size = rd_u16(data + 4);
    std::memcpy(hdr.structure, data + 6, 16);
    hdr.must_be_zero = rd_u16(data + 22);
    hdr.page_splits = rd_u16(data + 24);
    hdr.root_page = rd_u16(data + 26);
    hdr.must_be_neg1 = rd_i16(data + 28);
    hdr.total_pages = rd_u16(data + 30);
    hdr.n_levels = rd_u16(data + 32);
    hdr.total_entries = rd_u32(data + 34);
    return hdr.page_size >= 16;
}

bool M12Archive::walk_btree_leaves(
    const uint8_t* data,
    size_t size,
    const std::function<bool(const uint8_t*, size_t, uint16_t)>& cb) {
    M12BTreeHeader hdr;
    if (!parse_btree_header(data, size, hdr)) return false;
    if (hdr.total_pages == 0 || hdr.total_entries == 0) return true;

    const size_t pages_base = 38;
    uint16_t cur = hdr.root_page;
    for (uint16_t lvl = 1; lvl < hdr.n_levels; ++lvl) {
        size_t off = pages_base + static_cast<size_t>(cur) * hdr.page_size;
        if (off + 6 > size) return false;
        // Index page header: unused(2), n_entries(2), prev_page(2) = leftmost child
        cur = rd_u16(data + off + 4);
    }

    std::vector<uint8_t> visited(hdr.total_pages, 0);
    while (cur != 0xFFFF && cur < hdr.total_pages && !visited[cur]) {
        visited[cur] = 1;
        size_t off = pages_base + static_cast<size_t>(cur) * hdr.page_size;
        if (off + hdr.page_size > size) break;
        const uint8_t* pg = data + off;
        uint16_t n_ent = rd_u16(pg + 2);
        uint16_t next_leaf = rd_u16(pg + 6);
        if (!cb(pg + 8, hdr.page_size - 8, n_ent)) break;
        cur = next_leaf;
    }
    return true;
}

void M12Archive::lz77_decompress(const uint8_t* src, size_t src_len, std::vector<uint8_t>& out) {
    out.clear();
    out.reserve(src_len * 2);
    size_t pos = 0;
    while (pos < src_len) {
        uint8_t flags = src[pos++];
        for (int bit = 0; bit < 8 && pos < src_len; ++bit) {
            if (flags & (1u << bit)) {
                if (pos + 1 >= src_len) break;
                uint16_t w = static_cast<uint16_t>(src[pos] | (src[pos + 1] << 8));
                pos += 2;
                size_t dist = static_cast<size_t>(w & 0x0FFF) + 1;
                size_t len = static_cast<size_t>(w >> 12) + 3;
                for (size_t i = 0; i < len; ++i) {
                    if (dist <= out.size()) {
                        out.push_back(out[out.size() - dist]);
                    } else {
                        out.push_back(0);
                    }
                }
            } else {
                out.push_back(src[pos++]);
            }
        }
    }
}

bool M12Archive::open(const IsoFilesystem& fs, const std::string& iso_path) {
    close();
    fs_ = &fs;
    iso_path_ = iso_path;

    uint8_t hdr[16]{};
    if (!fs.read_range(iso_path, 0, 16, hdr)) return false;
    uint32_t magic = rd_u32(hdr + 0);
    if (magic != 0x00035F3F) return false;
    uint32_t dir_off = rd_u32(hdr + 4);
    file_size_ = rd_u32(hdr + 12);

    // Read directory FileHeader (9 bytes)
    uint8_t dfh[9]{};
    if (!fs.read_range(iso_path, dir_off, 9, dfh)) return false;
    uint32_t dir_used = rd_u32(dfh + 4);

    // Read full directory B-Tree
    std::vector<uint8_t> dir_buf(dir_used);
    if (!fs.read_range(iso_path, dir_off + 9, dir_used, dir_buf.data())) return false;

    std::vector<std::pair<std::string, uint32_t>> raw_entries;
    bool ok = walk_btree_leaves(dir_buf.data(), dir_buf.size(),
        [&](const uint8_t* payload, size_t payload_len, uint16_t n_ent) {
            size_t p = 0;
            for (uint16_t i = 0; i < n_ent && p < payload_len; ++i) {
                size_t start = p;
                while (p < payload_len && payload[p] != 0) ++p;
                if (p + 5 > payload_len) break;
                std::string name(reinterpret_cast<const char*>(payload + start), p - start);
                uint32_t off = rd_u32(payload + p + 1);
                raw_entries.emplace_back(std::move(name), off);
                p += 5;
            }
            return true;
        });
    if (!ok) return false;

    entries_.reserve(raw_entries.size());
    for (auto& [name, off] : raw_entries) {
        M12StreamInfo info;
        info.name = name;
        info.file_offset = off;
        // Lazily or eagerly read 9-byte stream header?
        // For fast open of MEDIA.M12 (12,786 entries), deferring or reading on demand avoids 12k seeks!
        // We set used_size = 0xFFFFFFFF as sentinel for lazy-stat on first read!
        info.reserved_size = 0;
        info.used_size = 0xFFFFFFFFu;
        info.flags = 0;
        entries_[to_upper(name)] = std::move(info);
    }

    open_ = true;
    return true;
}

void M12Archive::close() {
    entries_.clear();
    fs_ = nullptr;
    iso_path_.clear();
    open_ = false;
    file_size_ = 0;
}

bool M12Archive::has_stream(const std::string& name) const {
    return entries_.find(to_upper(name)) != entries_.end();
}

const M12StreamInfo* M12Archive::find_stream(const std::string& name) const {
    auto it = entries_.find(to_upper(name));
    if (it == entries_.end()) return nullptr;
    // Populate 9-byte header lazily if needed
    auto& info = const_cast<M12StreamInfo&>(it->second);
    if (info.used_size == 0xFFFFFFFFu && fs_) {
        uint8_t fh[9]{};
        if (fs_->read_range(iso_path_, info.file_offset, 9, fh)) {
            info.reserved_size = rd_u32(fh + 0);
            info.used_size = rd_u32(fh + 4);
            info.flags = fh[8];
        } else {
            info.used_size = 0;
        }
    }
    return &info;
}

std::vector<std::string> M12Archive::list_streams(const std::string& suffix_filter) const {
    std::string suf = to_upper(suffix_filter);
    std::vector<std::string> result;
    result.reserve(entries_.size());
    for (const auto& [k, v] : entries_) {
        if (suf.empty() || (k.size() >= suf.size() && k.compare(k.size() - suf.size(), suf.size(), suf) == 0)) {
            result.push_back(v.name);
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

bool M12Archive::read_stream(const std::string& name, std::vector<uint8_t>& out) const {
    const M12StreamInfo* info = find_stream(name);
    if (!info || !fs_) return false;
    out.resize(info->used_size);
    if (info->used_size == 0) return true;
    return fs_->read_range(iso_path_, static_cast<uint64_t>(info->file_offset) + 9, info->used_size, out.data());
}

bool M12Archive::read_stream_range(const std::string& name, uint32_t offset, uint32_t length, std::vector<uint8_t>& out) const {
    const M12StreamInfo* info = find_stream(name);
    if (!info || !fs_) return false;
    if (offset >= info->used_size) {
        out.clear();
        return true;
    }
    uint32_t to_read = std::min(length, info->used_size - offset);
    out.resize(to_read);
    if (to_read == 0) return true;
    return fs_->read_range(iso_path_, static_cast<uint64_t>(info->file_offset) + 9 + offset, to_read, out.data());
}

bool M12Archive::read_stream_range(const M12StreamInfo& info, uint32_t offset, uint32_t length, void* dst) const {
    if (!fs_ || offset + length > info.used_size) return false;
    return fs_->read_range(iso_path_, static_cast<uint64_t>(info.file_offset) + 9 + offset, length, dst);
}

} // namespace encarta
