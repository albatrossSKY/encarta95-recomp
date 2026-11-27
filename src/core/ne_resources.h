#pragma once

#include "core/iso_fs.h"

#include <cstdint>
#include <string>
#include <vector>

namespace encarta {

struct NeResourceEntry {
    uint16_t type_id = 0;       // Standard RT_* (high bit stripped) if type_name is empty
    std::string type_name;      // Custom resource type name (e.g. "WAVE")
    uint16_t res_id = 0;        // Resource numeric ID (high bit stripped) if res_name is empty
    std::string res_name;       // Custom resource string name
    uint32_t file_offset = 0;
    uint32_t byte_length = 0;
    uint16_t flags = 0;
};

// Extracts resources (BITMAP, WAVE, ICON, STRING, RCDATA, etc.) from 16-bit Win16 NE executables/DLLs.
class NeResourceReader {
public:
    static constexpr uint16_t kRtCursor = 1;
    static constexpr uint16_t kRtBitmap = 2;
    static constexpr uint16_t kRtIcon   = 3;
    static constexpr uint16_t kRtMenu   = 4;
    static constexpr uint16_t kRtDialog = 5;
    static constexpr uint16_t kRtString = 6;
    static constexpr uint16_t kRtRcData = 10;

    bool open(const IsoFilesystem& fs, const std::string& iso_path);
    void close();
    bool is_open() const { return open_; }

    const std::vector<NeResourceEntry>& entries() const { return entries_; }
    std::vector<NeResourceEntry> list_by_type(uint16_t rt_id) const;
    std::vector<NeResourceEntry> list_by_type_name(const std::string& type_name) const;

    bool read_resource(const NeResourceEntry& entry, std::vector<uint8_t>& out) const;
    bool read_resource_by_id(uint16_t rt_id, uint16_t res_id, std::vector<uint8_t>& out) const;
    bool read_resource_by_name(const std::string& type_name, uint16_t res_id, std::vector<uint8_t>& out) const;

    // Reads a string from Win16 NE RT_STRING table by its Windows string ID.
    bool read_string(uint16_t string_id, std::string& out) const;

private:
    const IsoFilesystem* fs_ = nullptr;
    std::string iso_path_;
    bool open_ = false;
    std::vector<NeResourceEntry> entries_;
};

} // namespace encarta
