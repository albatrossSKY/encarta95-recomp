#include "core/ne_resources.h"

#include <algorithm>
#include <cctype>

namespace encarta {

namespace {
inline uint16_t rd_u16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
inline uint32_t rd_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}
std::string to_upper(const std::string& s) {
    std::string r;
    r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    return r;
}
} // namespace

bool NeResourceReader::open(const IsoFilesystem& fs, const std::string& iso_path) {
    close();
    fs_ = &fs;
    iso_path_ = iso_path;

    uint8_t mz[64]{};
    if (!fs.read_range(iso_path, 0, 64, mz)) return false;
    if (mz[0] != 'M' || mz[1] != 'Z') return false;
    uint32_t ne_off = rd_u32(mz + 0x3C);

    uint8_t ne_hdr[64]{};
    if (!fs.read_range(iso_path, ne_off, 64, ne_hdr)) return false;
    if (ne_hdr[0] != 'N' || ne_hdr[1] != 'E') return false;

    uint16_t res_off = rd_u16(ne_hdr + 0x24);
    uint16_t resname_off = rd_u16(ne_hdr + 0x26);
    if (res_off == 0 || resname_off <= res_off) return false;

    uint32_t rtab_size = resname_off - res_off;
    std::vector<uint8_t> rtab(rtab_size);
    if (!fs.read_range(iso_path, ne_off + res_off, rtab_size, rtab.data())) return false;
    if (rtab.size() < 2) return false;

    uint16_t align_shift = rd_u16(rtab.data());
    size_t p = 2;

    auto read_pascal_name = [&](uint16_t off) -> std::string {
        if (off >= rtab.size()) return {};
        uint8_t len = rtab[off];
        if (off + 1 + len > rtab.size()) return {};
        return std::string(reinterpret_cast<const char*>(rtab.data() + off + 1), len);
    };

    while (p + 2 <= rtab.size()) {
        uint16_t raw_type = rd_u16(rtab.data() + p);
        if (raw_type == 0) break;
        if (p + 8 > rtab.size()) break;
        uint16_t count = rd_u16(rtab.data() + p + 2);
        p += 8;

        uint16_t type_id = 0;
        std::string type_name;
        if (raw_type & 0x8000) {
            type_id = raw_type & 0x7FFF;
        } else {
            type_name = read_pascal_name(raw_type);
        }

        for (uint16_t i = 0; i < count && p + 12 <= rtab.size(); ++i, p += 12) {
            const uint8_t* rec = rtab.data() + p;
            uint16_t off_units = rd_u16(rec + 0);
            uint16_t len_units = rd_u16(rec + 2);
            uint16_t flags = rd_u16(rec + 4);
            uint16_t raw_id = rd_u16(rec + 6);

            NeResourceEntry e;
            e.type_id = type_id;
            e.type_name = type_name;
            e.file_offset = static_cast<uint32_t>(off_units) << align_shift;
            e.byte_length = static_cast<uint32_t>(len_units) << align_shift;
            e.flags = flags;
            if (raw_id & 0x8000) {
                e.res_id = raw_id & 0x7FFF;
            } else {
                e.res_name = read_pascal_name(raw_id);
            }
            entries_.push_back(std::move(e));
        }
    }

    open_ = true;
    return true;
}

void NeResourceReader::close() {
    entries_.clear();
    fs_ = nullptr;
    iso_path_.clear();
    open_ = false;
}

std::vector<NeResourceEntry> NeResourceReader::list_by_type(uint16_t rt_id) const {
    std::vector<NeResourceEntry> out;
    for (const auto& e : entries_) {
        if (e.type_name.empty() && e.type_id == rt_id) out.push_back(e);
    }
    return out;
}

std::vector<NeResourceEntry> NeResourceReader::list_by_type_name(const std::string& type_name) const {
    std::string target = to_upper(type_name);
    std::vector<NeResourceEntry> out;
    for (const auto& e : entries_) {
        if (!e.type_name.empty() && to_upper(e.type_name) == target) out.push_back(e);
    }
    return out;
}

bool NeResourceReader::read_resource(const NeResourceEntry& entry, std::vector<uint8_t>& out) const {
    if (!fs_ || !open_) return false;
    out.resize(entry.byte_length);
    if (entry.byte_length == 0) return true;
    return fs_->read_range(iso_path_, entry.file_offset, entry.byte_length, out.data());
}

bool NeResourceReader::read_resource_by_id(uint16_t rt_id, uint16_t res_id, std::vector<uint8_t>& out) const {
    for (const auto& e : entries_) {
        if (e.type_name.empty() && e.type_id == rt_id && e.res_name.empty() && e.res_id == res_id) {
            return read_resource(e, out);
        }
    }
    return false;
}

bool NeResourceReader::read_resource_by_name(const std::string& type_name, uint16_t res_id, std::vector<uint8_t>& out) const {
    std::string target = to_upper(type_name);
    for (const auto& e : entries_) {
        if (!e.type_name.empty() && to_upper(e.type_name) == target && e.res_name.empty() && e.res_id == res_id) {
            return read_resource(e, out);
        }
    }
    return false;
}

bool NeResourceReader::read_string(uint16_t string_id, std::string& out) const {
    uint16_t bundle_id = static_cast<uint16_t>((string_id / 16) + 1);
    uint16_t index_in_bundle = static_cast<uint16_t>(string_id % 16);
    std::vector<uint8_t> buf;
    if (!read_resource_by_id(kRtString, bundle_id, buf)) return false;

    size_t p = 0;
    for (uint16_t i = 0; i <= index_in_bundle && p < buf.size(); ++i) {
        uint8_t len = buf[p++];
        if (p + len > buf.size()) return false;
        if (i == index_in_bundle) {
            out.assign(reinterpret_cast<const char*>(buf.data() + p), len);
            return true;
        }
        p += len;
    }
    return false;
}

} // namespace encarta
