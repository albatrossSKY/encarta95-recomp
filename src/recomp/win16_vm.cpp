#include "recomp/win16_vm.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace encarta {

namespace {

inline uint16_t rd16_raw(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
inline uint32_t rd32_raw(const uint8_t* p) {
    return static_cast<uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}
inline void wr16_raw(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>(v >> 8);
}
std::string to_upper(const std::string& s) {
    std::string r;
    r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    return r;
}

inline bool parity8(uint8_t v) {
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return (v & 1) == 0;
}

} // namespace

Win16Vm::Win16Vm() {
    fpu_reset();
    // Allocate a 64KB stack segment for host/DLL calls
    std::vector<uint8_t> stk(65536, 0);
    stack_sel_ = register_block(std::move(stk), 65536);
    ss_ = stack_sel_;
    gpr_[4] = 0xFF00; // SP
}

void Win16Vm::fpu_reset() {
    fpu_regs_.fill(0.0);
    fpu_top_ = 0;
    fpu_sw_ = 0;
    fpu_cw_ = 0x037F;
}

void Win16Vm::fpu_push(double v) {
    fpu_top_ = (fpu_top_ - 1) & 7;
    fpu_regs_[fpu_top_] = v;
}

double Win16Vm::fpu_pop() {
    double v = fpu_regs_[fpu_top_];
    fpu_top_ = (fpu_top_ + 1) & 7;
    return v;
}

double Win16Vm::fpu_read_ext80(uint16_t seg, uint16_t off) const {
    uint64_t mant = 0;
    for (int i = 0; i < 8; ++i) {
        mant |= static_cast<uint64_t>(read8(seg, static_cast<uint16_t>(off + i))) << (i * 8);
    }
    uint16_t exp_sign = read16(seg, static_cast<uint16_t>(off + 8));
    bool sign = (exp_sign & 0x8000) != 0;
    int exp = exp_sign & 0x7FFF;
    if (exp == 0 && mant == 0) return sign ? -0.0 : 0.0;
    if (exp == 0x7FFF) return sign ? -INFINITY : INFINITY;
    double val = std::ldexp(static_cast<double>(mant), exp - 16383 - 63);
    return sign ? -val : val;
}

void Win16Vm::fpu_write_ext80(uint16_t seg, uint16_t off, double v) {
    uint8_t buf[10]{};
    if (v != 0.0) {
        bool sign = std::signbit(v);
        double av = std::fabs(v);
        int exp2 = 0;
        double frac = std::frexp(av, &exp2); // av = frac * 2^exp2, frac in [0.5, 1.0)
        uint64_t mant = static_cast<uint64_t>(std::ldexp(frac, 64));
        int biased = exp2 - 1 + 16383;
        if (biased < 0) { biased = 0; mant = 0; }
        if (biased > 0x7FFF) { biased = 0x7FFF; mant = 0x8000000000000000ULL; }
        for (int i = 0; i < 8; ++i) buf[i] = static_cast<uint8_t>((mant >> (i * 8)) & 0xFF);
        uint16_t es = static_cast<uint16_t>((sign ? 0x8000 : 0) | (biased & 0x7FFF));
        buf[8] = static_cast<uint8_t>(es & 0xFF);
        buf[9] = static_cast<uint8_t>(es >> 8);
    }
    for (int i = 0; i < 10; ++i) write8(seg, static_cast<uint16_t>(off + i), buf[i]);
}

// ============================================================================
// Segmented Memory & LDT Selector Management
// ============================================================================

uint16_t Win16Vm::alloc_contiguous_selectors(uint16_t count) {
    if (count == 0) count = 1;
    // Start at index 16 (selector 0x0080) to keep 0 and low selectors reserved; cap below 0xFFC0 (idx 8184)
    for (size_t i = 16; i + count < 8160; ++i) {
        bool ok = true;
        for (size_t j = 0; j < count; ++j) {
            if (ldt_[i + j].valid) { ok = false; i += j; break; }
        }
        if (ok) {
            return static_cast<uint16_t>(i << kAhShift);
        }
    }
    return 0;
}

void Win16Vm::free_selectors(uint16_t base_sel, uint16_t count) {
    size_t idx = base_sel >> kAhShift;
    for (size_t j = 0; j < count && idx + j < ldt_.size(); ++j) {
        ldt_[idx + j] = {};
    }
}

uint16_t Win16Vm::register_block(std::vector<uint8_t>&& data, uint32_t min_size) {
    uint32_t actual = static_cast<uint32_t>(std::max<size_t>(data.size(), std::max<uint32_t>(min_size, 16)));
    if (data.size() < actual) data.resize(actual, 0);

    uint16_t num_sels = static_cast<uint16_t>((actual + 65535u) / 65536u);
    if (num_sels == 0) num_sels = 1;
    uint16_t base_sel = alloc_contiguous_selectors(num_sels);
    if (base_sel == 0) return 0;

    uint32_t id = next_block_id_++;
    uint32_t flat = next_flat_addr_;
    next_flat_addr_ += ((actual + 65535u) & ~65535u);

    MemoryBlock blk;
    blk.id = id;
    blk.data = std::move(data);
    blk.base_sel = base_sel;
    blk.num_sels = num_sels;
    blk.flat_base = flat;
    blk.alive = true;
    blocks_[id] = std::move(blk);

    size_t idx = base_sel >> kAhShift;
    for (uint16_t s = 0; s < num_sels; ++s) {
        uint32_t off = static_cast<uint32_t>(s) * 65536u;
        uint32_t rem = actual - off;
        SelectorDesc d;
        d.block_id = id;
        d.block_offset = off;
        d.limit = (rem >= 65536u) ? 65535u : (rem > 0 ? rem - 1 : 0);
        d.flat_base = flat + off;
        d.valid = true;
        ldt_[idx + s] = d;
    }
    return base_sel;
}

Win16Vm::MemoryBlock* Win16Vm::find_block_by_sel(uint16_t sel) {
    size_t idx = sel >> kAhShift;
    if (idx >= ldt_.size() || !ldt_[idx].valid) return nullptr;
    auto it = blocks_.find(ldt_[idx].block_id);
    if (it == blocks_.end() || !it->second.alive) return nullptr;
    return &it->second;
}

const Win16Vm::MemoryBlock* Win16Vm::find_block_by_sel(uint16_t sel) const {
    size_t idx = sel >> kAhShift;
    if (idx >= ldt_.size() || !ldt_[idx].valid) return nullptr;
    auto it = blocks_.find(ldt_[idx].block_id);
    if (it == blocks_.end() || !it->second.alive) return nullptr;
    return &it->second;
}

uint16_t Win16Vm::global_alloc(uint16_t flags, uint32_t size) {
    (void)flags;
    if (size == 0) size = 16;
    std::vector<uint8_t> buf(size, 0);
    return register_block(std::move(buf), size);
}

uint16_t Win16Vm::global_realloc(uint16_t hmem, uint32_t new_size, uint16_t flags) {
    (void)flags;
    auto* blk = find_block_by_sel(hmem);
    if (!blk) return 0;
    if (new_size == 0) new_size = 16;
    uint16_t new_sels = static_cast<uint16_t>((new_size + 65535u) / 65536u);
    if (new_sels == 0) new_sels = 1;

    if (new_sels <= blk->num_sels) {
        blk->data.resize(new_size, 0);
        size_t idx = blk->base_sel >> kAhShift;
        for (uint16_t s = 0; s < new_sels; ++s) {
            uint32_t off = static_cast<uint32_t>(s) * 65536u;
            uint32_t rem = new_size - off;
            ldt_[idx + s].limit = (rem >= 65536u) ? 65535u : (rem > 0 ? rem - 1 : 0);
        }
        return blk->base_sel;
    }

    // Need more contiguous selectors — migrate block to fresh selector range
    std::vector<uint8_t> moved = std::move(blk->data);
    moved.resize(new_size, 0);
    uint16_t old_sel = blk->base_sel;
    uint16_t old_cnt = blk->num_sels;
    uint32_t old_id = blk->id;
    free_selectors(old_sel, old_cnt);
    blocks_.erase(old_id);
    return register_block(std::move(moved), new_size);
}

uint16_t Win16Vm::global_free(uint16_t hmem) {
    auto* blk = find_block_by_sel(hmem);
    if (!blk) return hmem; // non-zero = error
    uint16_t bsel = blk->base_sel;
    uint16_t bcnt = blk->num_sels;
    uint32_t bid = blk->id;
    free_selectors(bsel, bcnt);
    blocks_.erase(bid);
    return 0; // NULL = success
}

uint32_t Win16Vm::global_size(uint16_t hmem) const {
    const auto* blk = find_block_by_sel(hmem);
    return blk ? static_cast<uint32_t>(blk->data.size()) : 0;
}

uint8_t* Win16Vm::global_ptr(uint16_t hmem) {
    auto* blk = find_block_by_sel(hmem);
    return blk ? blk->data.data() : nullptr;
}

const uint8_t* Win16Vm::global_ptr(uint16_t hmem) const {
    const auto* blk = find_block_by_sel(hmem);
    return blk ? blk->data.data() : nullptr;
}

uint8_t* Win16Vm::resolve_ptr(uint16_t seg, uint16_t off, size_t min_bytes) {
    size_t idx = seg >> kAhShift;
    if (idx >= ldt_.size() || !ldt_[idx].valid) return nullptr;
    const auto& d = ldt_[idx];
    auto it = blocks_.find(d.block_id);
    if (it == blocks_.end() || !it->second.alive) return nullptr;
    size_t pos = static_cast<size_t>(d.block_offset) + off;
    if (pos + min_bytes > it->second.data.size()) return nullptr;
    return it->second.data.data() + pos;
}

const uint8_t* Win16Vm::resolve_ptr(uint16_t seg, uint16_t off, size_t min_bytes) const {
    size_t idx = seg >> kAhShift;
    if (idx >= ldt_.size() || !ldt_[idx].valid) return nullptr;
    const auto& d = ldt_[idx];
    auto it = blocks_.find(d.block_id);
    if (it == blocks_.end() || !it->second.alive) return nullptr;
    size_t pos = static_cast<size_t>(d.block_offset) + off;
    if (pos + min_bytes > it->second.data.size()) return nullptr;
    return it->second.data.data() + pos;
}

uint8_t Win16Vm::read8(uint16_t seg, uint16_t off) const {
    const uint8_t* p = resolve_ptr(seg, off, 1);
    return p ? *p : 0;
}
uint16_t Win16Vm::read16(uint16_t seg, uint16_t off) const {
    const uint8_t* p = resolve_ptr(seg, off, 2);
    if (p) return rd16_raw(p);
    return static_cast<uint16_t>(read8(seg, off) | (read8(seg, static_cast<uint16_t>(off + 1)) << 8));
}
uint32_t Win16Vm::read32(uint16_t seg, uint16_t off) const {
    const uint8_t* p = resolve_ptr(seg, off, 4);
    if (p) return rd32_raw(p);
    return static_cast<uint32_t>(read16(seg, off)) | (static_cast<uint32_t>(read16(seg, static_cast<uint16_t>(off + 2))) << 16);
}
void Win16Vm::write8(uint16_t seg, uint16_t off, uint8_t v) {
    uint8_t* p = resolve_ptr(seg, off, 1);
    if (p) *p = v;
}
void Win16Vm::write16(uint16_t seg, uint16_t off, uint16_t v) {
    uint8_t* p = resolve_ptr(seg, off, 2);
    if (p) { wr16_raw(p, v); return; }
    write8(seg, off, static_cast<uint8_t>(v & 0xFF));
    write8(seg, static_cast<uint16_t>(off + 1), static_cast<uint8_t>(v >> 8));
}
void Win16Vm::write32(uint16_t seg, uint16_t off, uint32_t v) {
    write16(seg, off, static_cast<uint16_t>(v & 0xFFFF));
    write16(seg, static_cast<uint16_t>(off + 2), static_cast<uint16_t>(v >> 16));
}

// ============================================================================
// Local Heap inside DGROUP
// ============================================================================

void Win16Vm::local_init(uint16_t seg, uint16_t start, uint16_t end) {
    local_heap_seg_ = seg ? seg : ds_;
    // Place local heap safely after DGROUP static data (aligned to 16 bytes)
    uint16_t base = start;
    if (base == 0) {
        base = 0x5000; // DGROUP static data in POEMWINC is ~0x3E70 bytes
    }
    uint16_t lim = (end > base) ? end : 0xFFE0;
    if (lim < base + 0x1000) lim = 0xFFE0;
    local_heap_next_ = (base + 15u) & ~15u;
    local_heap_end_ = lim;
    local_chunks_.clear();
}

uint16_t Win16Vm::local_alloc(uint16_t flags, uint16_t bytes) {
    if (local_heap_seg_ == 0) local_init(dgroup_sel_, 0, 0);
    uint16_t sz = (bytes == 0) ? 16 : static_cast<uint16_t>((bytes + 7u) & ~7u);

    // First-fit reuse of freed chunk
    for (auto& c : local_chunks_) {
        if (!c.used && c.size >= sz) {
            c.used = true;
            if (flags & 0x0040 /* LMEM_ZEROINIT */) {
                uint8_t* p = resolve_ptr(local_heap_seg_, c.offset, sz);
                if (p) std::memset(p, 0, sz);
            }
            return c.offset;
        }
    }

    if (static_cast<uint32_t>(local_heap_next_) + sz > local_heap_end_) return 0;
    uint16_t off = local_heap_next_;
    local_heap_next_ = static_cast<uint16_t>(local_heap_next_ + sz);
    local_chunks_.push_back({off, sz, true});
    if (flags & 0x0040) {
        uint8_t* p = resolve_ptr(local_heap_seg_, off, sz);
        if (p) std::memset(p, 0, sz);
    }
    return off;
}

uint16_t Win16Vm::local_realloc(uint16_t hmem, uint16_t bytes, uint16_t flags) {
    for (auto& c : local_chunks_) {
        if (c.used && c.offset == hmem) {
            if (bytes <= c.size) return hmem;
            uint16_t nh = local_alloc(flags, bytes);
            if (!nh) return 0;
            uint8_t* dst = resolve_ptr(local_heap_seg_, nh, c.size);
            const uint8_t* src = resolve_ptr(local_heap_seg_, c.offset, c.size);
            if (dst && src) std::memcpy(dst, src, c.size);
            c.used = false;
            return nh;
        }
    }
    return local_alloc(flags, bytes);
}

uint16_t Win16Vm::local_free(uint16_t hmem) {
    for (auto& c : local_chunks_) {
        if (c.used && c.offset == hmem) {
            c.used = false;
            return 0;
        }
    }
    return 0;
}

uint16_t Win16Vm::local_size(uint16_t hmem) const {
    for (const auto& c : local_chunks_) {
        if (c.used && c.offset == hmem) return c.size;
    }
    return 0;
}

// ============================================================================
// NE DLL Loader
// ============================================================================

uint16_t Win16Vm::register_thunk(const std::string& mod, uint16_t ord, const std::string& name) {
    std::string key = to_upper(mod) + "#" + std::to_string(ord) + "#" + to_upper(name);
    auto it = thunk_dedup_.find(key);
    if (it != thunk_dedup_.end()) return it->second;
    uint16_t ip = static_cast<uint16_t>(thunks_.size() * 4);
    thunks_.push_back({to_upper(mod), ord, to_upper(name)});
    thunk_dedup_[key] = ip;
    return ip;
}

bool Win16Vm::load_ne_dll(const uint8_t* data, size_t size) {
    if (!data || size < 64 || data[0] != 'M' || data[1] != 'Z') {
        last_error_ = "Invalid MZ header";
        return false;
    }
    uint32_t ne_off = rd32_raw(data + 0x3C);
    if (ne_off + 64 > size || data[ne_off] != 'N' || data[ne_off + 1] != 'E') {
        last_error_ = "Invalid NE header";
        return false;
    }
    const uint8_t* ne = data + ne_off;
    size_t ne_rem = size - ne_off;

    uint16_t ent_off      = rd16_raw(ne + 0x04);
    uint16_t ent_len      = rd16_raw(ne + 0x06);
    uint16_t autodata_seg = rd16_raw(ne + 0x0E);
    uint16_t heap_size    = rd16_raw(ne + 0x10);
    uint16_t init_ip      = rd16_raw(ne + 0x14);
    uint16_t init_cs      = rd16_raw(ne + 0x16);
    uint16_t n_segs       = rd16_raw(ne + 0x1C);
    uint16_t n_modrefs    = rd16_raw(ne + 0x1E);
    uint16_t nonres_len   = rd16_raw(ne + 0x20);
    uint16_t seg_off      = rd16_raw(ne + 0x22);
    uint16_t resname_off  = rd16_raw(ne + 0x26);
    uint16_t modref_off   = rd16_raw(ne + 0x28);
    uint16_t imp_off      = rd16_raw(ne + 0x2A);
    uint32_t nonres_off   = rd32_raw(ne + 0x2C);
    uint16_t align_shift  = rd16_raw(ne + 0x32);
    uint32_t align        = 1u << align_shift;

    // 1. Load all NE segments into LDT blocks
    seg_selectors_.assign(n_segs + 1, 0);
    struct SegMeta { uint32_t file_off; uint32_t file_len; uint16_t flags; uint32_t mem_len; };
    std::vector<SegMeta> seg_meta(n_segs + 1);

    for (uint16_t i = 1; i <= n_segs; ++i) {
        const uint8_t* sd = ne + seg_off + (i - 1) * 8;
        uint16_t f_sec = rd16_raw(sd + 0);
        uint16_t f_len = rd16_raw(sd + 2);
        uint16_t fl    = rd16_raw(sd + 4);
        uint16_t minal = rd16_raw(sd + 6);

        uint32_t f_off = static_cast<uint32_t>(f_sec) * align;
        uint32_t actual_flen = (f_sec == 0) ? 0 : ((f_len == 0) ? 65536u : f_len);
        uint32_t alloc_len = (minal == 0 && f_sec != 0) ? 65536u : std::max<uint32_t>(actual_flen, minal);
        if (i == autodata_seg) {
            alloc_len = 65536u; // Full 64KB DGROUP for static data + local heap
        } else if (alloc_len < 65536u) {
            // Pad slightly to avoid harmless word-overread at segment tail
            alloc_len = std::min<uint32_t>(65536u, alloc_len + 256u);
        }

        std::vector<uint8_t> mem(alloc_len, 0);
        if (actual_flen > 0 && f_off + actual_flen <= size) {
            std::memcpy(mem.data(), data + f_off, actual_flen);
        }

        uint16_t sel = register_block(std::move(mem), alloc_len);
        if (!sel) {
            last_error_ = "Failed to allocate segment selector";
            return false;
        }
        seg_selectors_[i] = sel;
        seg_meta[i] = {f_off, actual_flen, fl, alloc_len};
    }

    if (autodata_seg >= 1 && autodata_seg <= n_segs) {
        dgroup_sel_ = seg_selectors_[autodata_seg];
    }

    // 2. Parse Entry Table (exported ordinals -> seg:off)
    exports_by_ord_.clear();
    exports_by_name_.clear();
    {
        size_t p = ent_off;
        size_t end = std::min<size_t>(ne_rem, ent_off + ent_len);
        uint16_t ord = 1;
        while (p + 2 <= end) {
            uint8_t cnt = ne[p];
            uint8_t ind = ne[p + 1];
            p += 2;
            if (cnt == 0) break;
            if (ind == 0) {
                ord = static_cast<uint16_t>(ord + cnt);
            } else if (ind == 0xFF) {
                for (uint8_t k = 0; k < cnt && p + 6 <= end; ++k, p += 6, ++ord) {
                    uint8_t seg_idx = ne[p + 3];
                    uint16_t off = rd16_raw(ne + p + 4);
                    if (seg_idx >= 1 && seg_idx <= n_segs) {
                        exports_by_ord_[ord] = {seg_selectors_[seg_idx], off};
                    }
                }
            } else {
                for (uint8_t k = 0; k < cnt && p + 3 <= end; ++k, p += 3, ++ord) {
                    uint16_t off = rd16_raw(ne + p + 1);
                    if (ind <= n_segs) {
                        exports_by_ord_[ord] = {seg_selectors_[ind], off};
                    }
                }
            }
        }
    }

    // Parse Resident & Non-Resident Name Tables
    auto parse_names = [&](const uint8_t* base, size_t len) {
        size_t p = 0;
        while (p < len && base[p] != 0) {
            uint8_t nlen = base[p];
            if (p + 3 + nlen > len) break;
            std::string nm(reinterpret_cast<const char*>(base + p + 1), nlen);
            uint16_t ord = rd16_raw(base + p + 1 + nlen);
            if (ord != 0) exports_by_name_[to_upper(nm)] = ord;
            p += 3 + nlen;
        }
    };
    if (resname_off < modref_off && modref_off <= ne_rem) {
        parse_names(ne + resname_off, modref_off - resname_off);
    }
    if (nonres_off + nonres_len <= size && nonres_len > 0) {
        parse_names(data + nonres_off, nonres_len);
    }

    // 3. Parse Imported Module Reference Table
    std::vector<std::string> mod_names(n_modrefs + 1);
    for (uint16_t i = 1; i <= n_modrefs; ++i) {
        uint16_t mo = rd16_raw(ne + modref_off + (i - 1) * 2);
        if (imp_off + mo < ne_rem) {
            uint8_t l = ne[imp_off + mo];
            if (imp_off + mo + 1 + l <= ne_rem) {
                mod_names[i] = to_upper(std::string(reinterpret_cast<const char*>(ne + imp_off + mo + 1), l));
            }
        }
    }

    // 4. Apply NE Relocations for every segment
    for (uint16_t i = 1; i <= n_segs; ++i) {
        if (!(seg_meta[i].flags & 0x0100)) continue;
        uint32_t rel_base = seg_meta[i].file_off + seg_meta[i].file_len;
        if (rel_base + 2 > size) continue;
        uint16_t n_rel = rd16_raw(data + rel_base);
        uint16_t cur_seg = seg_selectors_[i];

        for (uint16_t r = 0; r < n_rel; ++r) {
            uint32_t rec_off = rel_base + 2 + static_cast<uint32_t>(r) * 8;
            if (rec_off + 8 > size) break;
            uint8_t src_type = data[rec_off + 0];
            uint8_t rflags   = data[rec_off + 1];
            uint16_t patch_off = rd16_raw(data + rec_off + 2);
            uint16_t idx     = rd16_raw(data + rec_off + 4);
            uint16_t val     = rd16_raw(data + rec_off + 6);

            uint8_t rtype = rflags & 0x03;
            bool additive = (rflags & 0x04) != 0;

            if (rtype == 3) {
                // OSFIXUP (x87 floating-point emulator fixup): leave native x87 opcodes intact!
                continue;
            }

            uint16_t target_seg = 0;
            uint16_t target_off = 0;

            if (rtype == 0 /* INTERNALREF */) {
                if (idx == 0xFF) {
                    auto eit = exports_by_ord_.find(val);
                    if (eit == exports_by_ord_.end()) continue;
                    target_seg = eit->second.first;
                    target_off = eit->second.second;
                } else if (idx >= 1 && idx <= n_segs) {
                    target_seg = seg_selectors_[idx];
                    target_off = val;
                } else {
                    continue;
                }
            } else if (rtype == 1 /* IMPORTORD */) {
                const std::string& mod = (idx >= 1 && idx <= n_modrefs) ? mod_names[idx] : "";
                if (mod == "KERNEL" && val == 113) {
                    target_seg = 0;
                    target_off = kAhShift;
                } else if (mod == "KERNEL" && val == 114) {
                    target_seg = 0;
                    target_off = kAhIncr;
                } else if (mod == "KERNEL" && val == 178) {
                    target_seg = 0;
                    target_off = 0x0425; // __WINFLAGS (PMODE | CPU386 | ENHANCED | 80x87)
                } else {
                    target_seg = kThunkSeg;
                    target_off = register_thunk(mod, val, "");
                }
            } else if (rtype == 2 /* IMPORTNAME */) {
                const std::string& mod = (idx >= 1 && idx <= n_modrefs) ? mod_names[idx] : "";
                std::string fn;
                if (imp_off + val < ne_rem) {
                    uint8_t l = ne[imp_off + val];
                    if (imp_off + val + 1 + l <= ne_rem) {
                        fn.assign(reinterpret_cast<const char*>(ne + imp_off + val + 1), l);
                    }
                }
                if (mod == "KERNEL" && to_upper(fn) == "__AHSHIFT") {
                    target_seg = 0; target_off = kAhShift;
                } else if (mod == "KERNEL" && to_upper(fn) == "__AHINCR") {
                    target_seg = 0; target_off = kAhIncr;
                } else {
                    target_seg = kThunkSeg;
                    target_off = register_thunk(mod, 0, fn);
                }
            }

            auto apply_one = [&](uint16_t off) {
                if (src_type == 2 /* 16-bit selector */) {
                    uint16_t v = additive ? static_cast<uint16_t>(read16(cur_seg, off) + target_seg) : target_seg;
                    write16(cur_seg, off, v);
                } else if (src_type == 3 /* 32-bit far pointer off:seg */) {
                    if (additive) {
                        write16(cur_seg, off, static_cast<uint16_t>(read16(cur_seg, off) + target_off));
                        write16(cur_seg, static_cast<uint16_t>(off + 2), target_seg);
                    } else {
                        write16(cur_seg, off, target_off);
                        write16(cur_seg, static_cast<uint16_t>(off + 2), target_seg);
                    }
                } else if (src_type == 5 /* 16-bit offset */) {
                    uint16_t v = additive ? static_cast<uint16_t>(read16(cur_seg, off) + target_off) : target_off;
                    write16(cur_seg, off, v);
                } else if (src_type == 0 /* low byte */) {
                    uint8_t v = additive ? static_cast<uint8_t>(read8(cur_seg, off) + (target_off & 0xFF)) : static_cast<uint8_t>(target_off & 0xFF);
                    write8(cur_seg, off, v);
                }
            };

            if (additive) {
                apply_one(patch_off);
            } else {
                uint16_t cur = patch_off;
                int guard = 0;
                while (cur != 0xFFFF && guard++ < 4096) {
                    uint16_t next = read16(cur_seg, cur);
                    apply_one(cur);
                    cur = next;
                }
            }
        }
    }

    // 5. Initialize DGROUP local heap & execute DLL LibMain entry point
    if (dgroup_sel_) {
        local_init(dgroup_sel_, 0, 0);
    }

    if (init_cs >= 1 && init_cs <= n_segs) {
        ds_ = dgroup_sel_;
        es_ = 0;
        ss_ = stack_sel_;
        gpr_[4] = 0xFF00; // SP
        gpr_[7] = dgroup_sel_; // DI = hInstance
        gpr_[1] = heap_size;   // CX = cbHeap
        gpr_[6] = 0;           // SI = cmdline
        push16(kRetSeg);
        push16(0);
        cs_ = seg_selectors_[init_cs];
        ip_ = init_ip;
        if (!run_until_return(5'000'000)) {
            return false;
        }
    }

    loaded_ = true;
    return true;
}

bool Win16Vm::get_export(uint16_t ordinal, uint16_t& out_seg, uint16_t& out_off) const {
    auto it = exports_by_ord_.find(ordinal);
    if (it == exports_by_ord_.end()) return false;
    out_seg = it->second.first;
    out_off = it->second.second;
    return true;
}

bool Win16Vm::get_export(const std::string& name, uint16_t& out_seg, uint16_t& out_off) const {
    auto it = exports_by_name_.find(to_upper(name));
    if (it == exports_by_name_.end()) return false;
    return get_export(it->second, out_seg, out_off);
}

bool Win16Vm::call_far(uint16_t seg, uint16_t off, const std::vector<uint16_t>& push_words, uint32_t& out_dx_ax) {
    if (!loaded_) return false;
    fpu_reset();
    ds_ = dgroup_sel_;
    es_ = dgroup_sel_;
    ss_ = stack_sel_;
    // Reset SP cleanly below any host scratch area at 0xF000..0xFFFF
    gpr_[4] = 0xE000;
    gpr_[5] = 0xE000;
    flags_ = 0x0202;

    for (uint16_t w : push_words) push16(w);
    push16(kRetSeg);
    push16(0x0000);

    cs_ = seg;
    ip_ = off;
    if (!run_until_return()) return false;

    uint16_t ax = get_r16(0);
    uint16_t dx = get_r16(2);
    out_dx_ax = (static_cast<uint32_t>(dx) << 16) | ax;
    return true;
}

// ============================================================================
// Win16 API Thunks (KERNEL / GDI / USER / win87em)
// ============================================================================

bool Win16Vm::dispatch_thunk(uint16_t ip) {
    size_t idx = ip / 4;
    if (idx >= thunks_.size()) {
        last_error_ = "Invalid thunk IP";
        return false;
    }
    const auto& th = thunks_[idx];

    // Far return address is at SS:[SP] (IP) and SS:[SP+2] (CS); arguments start at SS:[SP+4]
    uint16_t ret_ip = pop16();
    uint16_t ret_cs = pop16();

    // Helper to read Pascal stack args (pushed left-to-right, so rightmost arg is at SP+0!)
    auto arg16 = [&](uint16_t byte_off) -> uint16_t {
        return read16(ss_, static_cast<uint16_t>(get_r16(4) + byte_off));
    };
    auto arg32 = [&](uint16_t byte_off) -> uint32_t {
        return read32(ss_, static_cast<uint16_t>(get_r16(4) + byte_off));
    };
    auto pop_args = [&](uint16_t bytes) {
        set_r16(4, static_cast<uint16_t>(get_r16(4) + bytes));
    };

    if (th.module == "KERNEL") {
        switch (th.ordinal) {
            case 1: // FatalExit(int code)
                pop_args(2);
                last_error_ = "Win16 KERNEL.FatalExit called";
                return false;
            case 3: // GetVersion() -> DWORD (AL=3, AH=10 Win3.10; DL=5, DH=0 DOS 5.0)
                set_r16(0, 0x0A03);
                set_r16(2, 0x0005);
                break;
            case 4: { // LocalInit(wSeg, pStart, pEnd) -> BOOL
                uint16_t pEnd = arg16(0);
                uint16_t pStart = arg16(2);
                uint16_t wSeg = arg16(4);
                pop_args(6);
                local_init(wSeg ? wSeg : ds_, pStart, pEnd);
                set_r16(0, 1);
                break;
            }
            case 5: { // LocalAlloc(wFlags, wBytes) -> HLOCAL
                uint16_t wBytes = arg16(0);
                uint16_t wFlags = arg16(2);
                pop_args(4);
                set_r16(0, local_alloc(wFlags, wBytes));
                break;
            }
            case 6: { // LocalReAlloc(hMem, wBytes, wFlags) -> HLOCAL
                uint16_t wFlags = arg16(0);
                uint16_t wBytes = arg16(2);
                uint16_t hMem = arg16(4);
                pop_args(6);
                set_r16(0, local_realloc(hMem, wBytes, wFlags));
                break;
            }
            case 7: { // LocalFree(hMem) -> HLOCAL (NULL=ok)
                uint16_t hMem = arg16(0);
                pop_args(2);
                set_r16(0, local_free(hMem));
                break;
            }
            case 8: { // LocalLock(hMem) -> PSTR
                uint16_t hMem = arg16(0);
                pop_args(2);
                set_r16(0, hMem);
                break;
            }
            case 9: { // LocalUnlock(hMem) -> BOOL
                pop_args(2);
                set_r16(0, 0);
                break;
            }
            case 10: { // LocalSize(hMem) -> UINT
                uint16_t hMem = arg16(0);
                pop_args(2);
                set_r16(0, local_size(hMem));
                break;
            }
            case 13: { // LocalCompact(wMinFree) -> UINT
                pop_args(2);
                set_r16(0, static_cast<uint16_t>(local_heap_end_ > local_heap_next_ ? local_heap_end_ - local_heap_next_ : 0));
                break;
            }
            case 15: { // GlobalAlloc(wFlags, dwBytes) -> HGLOBAL
                uint32_t dwBytes = arg32(0);
                uint16_t wFlags = arg16(4);
                pop_args(6);
                set_r16(0, global_alloc(wFlags, dwBytes));
                break;
            }
            case 16: { // GlobalReAlloc(hMem, dwBytes, wFlags) -> HGLOBAL
                uint16_t wFlags = arg16(0);
                uint32_t dwBytes = arg32(2);
                uint16_t hMem = arg16(6);
                pop_args(8);
                set_r16(0, global_realloc(hMem, dwBytes, wFlags));
                break;
            }
            case 17: { // GlobalFree(hMem) -> HGLOBAL (NULL=ok)
                uint16_t hMem = arg16(0);
                pop_args(2);
                set_r16(0, global_free(hMem));
                break;
            }
            case 18: { // GlobalLock(hMem) -> void far* (DX:AX)
                uint16_t hMem = arg16(0);
                pop_args(2);
                if (find_block_by_sel(hMem)) {
                    set_r16(2, hMem); // DX = selector
                    set_r16(0, 0);    // AX = offset 0
                } else {
                    set_r16(2, 0);
                    set_r16(0, 0);
                }
                break;
            }
            case 19: { // GlobalUnlock(hMem) -> BOOL
                pop_args(2);
                set_r16(0, 0);
                break;
            }
            case 20: { // GlobalSize(hMem) -> DWORD (DX:AX)
                uint16_t hMem = arg16(0);
                pop_args(2);
                uint32_t sz = global_size(hMem);
                set_r16(0, static_cast<uint16_t>(sz & 0xFFFF));
                set_r16(2, static_cast<uint16_t>(sz >> 16));
                break;
            }
            case 21: { // GlobalHandle(wMem) -> DWORD (DX:AX)
                uint16_t sel = arg16(0);
                pop_args(2);
                const auto* b = find_block_by_sel(sel);
                uint16_t h = b ? b->base_sel : 0;
                set_r16(0, h);
                set_r16(2, h);
                break;
            }
            case 23: { // LockSegment(wSeg) -> HGLOBAL
                uint16_t wSeg = arg16(0);
                pop_args(2);
                set_r16(0, wSeg == 0xFFFF ? ds_ : wSeg);
                break;
            }
            case 24: { // UnlockSegment(wSeg) -> HGLOBAL
                pop_args(2);
                set_r16(0, 0);
                break;
            }
            case 25: { // GlobalCompact(dwMinFree) -> DWORD
                pop_args(4);
                set_r16(0, 0x0000);
                set_r16(2, 0x0100); // 16 MB free
                break;
            }
            case 48: { // IsTaskLocked() -> HTASK (0)
                set_r16(0, 0);
                break;
            }
            case 81: { // _lclose(HFILE) -> HFILE (0=ok, -1=err)
                uint16_t hf = arg16(0);
                pop_args(2);
                set_r16(0, vfs_close(hf) ? 0 : 0xFFFF);
                break;
            }
            case 82: { // _lread(HFILE, void far*, UINT) -> UINT
                uint16_t cnt = arg16(0);
                uint16_t boff = arg16(2);
                uint16_t bseg = arg16(4);
                uint16_t hf = arg16(6);
                pop_args(8);
                uint32_t got = vfs_read(hf, bseg, boff, cnt);
                set_r16(0, got == 0xFFFFFFFFu ? 0xFFFF : static_cast<uint16_t>(got));
                break;
            }
            case 83: { // _lcreat(LPCSTR, int) -> HFILE (read-only VFS -> error)
                pop_args(6);
                set_r16(0, 0xFFFF);
                break;
            }
            case 84: { // _llseek(HFILE, LONG, int) -> LONG
                uint16_t origin = arg16(0);
                int32_t offset = static_cast<int32_t>(arg32(2));
                uint16_t hf = arg16(6);
                pop_args(8);
                int32_t res = vfs_seek(hf, offset, static_cast<int>(origin));
                set_r16(0, static_cast<uint16_t>(res & 0xFFFF));
                set_r16(2, static_cast<uint16_t>((static_cast<uint32_t>(res) >> 16) & 0xFFFF));
                break;
            }
            case 85: { // _lopen(LPCSTR path, int mode) -> HFILE
                uint16_t mode = arg16(0);
                uint16_t poff = arg16(2);
                uint16_t pseg = arg16(4);
                pop_args(6);
                (void)mode;
                std::string p = read_cstr(pseg, poff);
                set_r16(0, vfs_open(p));
                break;
            }
            case 86: { // _lwrite(HFILE, const void far*, UINT) -> UINT
                pop_args(8);
                set_r16(0, 0xFFFF);
                break;
            }
            case 88: { // lstrcpy(LPSTR dst, LPCSTR src) -> LPSTR
                uint16_t soff = arg16(0);
                uint16_t sseg = arg16(2);
                uint16_t doff = arg16(4);
                uint16_t dseg = arg16(6);
                pop_args(8);
                std::string s = read_cstr(sseg, soff, 4096);
                write_cstr(dseg, doff, s);
                set_r16(0, doff);
                set_r16(2, dseg);
                break;
            }
            case 90: { // lstrlen(LPCSTR s) -> int
                uint16_t soff = arg16(0);
                uint16_t sseg = arg16(2);
                pop_args(4);
                std::string s = read_cstr(sseg, soff, 65535);
                set_r16(0, static_cast<uint16_t>(s.size()));
                break;
            }
            case 91: { // InitTask() -> BOOL
                set_r16(0, 1);
                break;
            }
            case 102: { // DOS3Call() -> INT 21h
                handle_dos_int21();
                break;
            }
            case 115: { // OutputDebugString(LPCSTR)
                pop_args(4);
                break;
            }
            case 131: { // GetDOSEnvironment() -> LPSTR
                if (dos_env_sel_ == 0) {
                    dos_env_sel_ = global_alloc(0, 64);
                }
                set_r16(0, 0);
                set_r16(2, dos_env_sel_);
                break;
            }
            case 132: { // GetWinFlags() -> DWORD
                // WF_PMODE(1) | WF_CPU386(4) | WF_ENHANCED(0x20) | WF_80x87(0x400)
                set_r16(0, 0x0425);
                set_r16(2, 0x0000);
                break;
            }
            case 349: { // _hread(HFILE, void huge*, LONG) -> LONG
                uint32_t cnt = arg32(0);
                uint16_t boff = arg16(4);
                uint16_t bseg = arg16(6);
                uint16_t hf = arg16(8);
                pop_args(10);
                uint32_t got = vfs_read(hf, bseg, boff, cnt);
                set_r16(0, static_cast<uint16_t>(got & 0xFFFF));
                set_r16(2, static_cast<uint16_t>((got >> 16) & 0xFFFF));
                break;
            }
            case 350: { // _hwrite(HFILE, const void huge*, LONG) -> LONG
                pop_args(10);
                set_r16(0, 0xFFFF);
                set_r16(2, 0xFFFF);
                break;
            }
            case 137: { // FatalAppExit(UINT, LPCSTR)
                pop_args(6);
                last_error_ = "Win16 KERNEL.FatalAppExit called";
                return false;
            }
            case 170: { // AllocCStoDSAlias(sel) -> sel
                uint16_t sel = arg16(0);
                pop_args(2);
                size_t si = sel >> kAhShift;
                uint16_t nsel = alloc_contiguous_selectors(1);
                if (nsel && si < ldt_.size() && ldt_[si].valid) {
                    ldt_[nsel >> kAhShift] = ldt_[si];
                }
                set_r16(0, nsel);
                break;
            }
            case 175: { // AllocSelector(sel) -> sel
                uint16_t sel = arg16(0);
                pop_args(2);
                uint16_t nsel = alloc_contiguous_selectors(1);
                if (nsel) {
                    size_t si = sel >> kAhShift;
                    if (sel != 0 && si < ldt_.size() && ldt_[si].valid) {
                        ldt_[nsel >> kAhShift] = ldt_[si];
                    } else {
                        ldt_[nsel >> kAhShift].valid = true;
                        ldt_[nsel >> kAhShift].limit = 0xFFFF;
                    }
                }
                set_r16(0, nsel);
                break;
            }
            case 176: { // FreeSelector(sel) -> 0
                uint16_t sel = arg16(0);
                pop_args(2);
                free_selectors(sel, 1);
                set_r16(0, 0);
                break;
            }
            case 186: { // GetSelectorBase(sel) -> DWORD
                uint16_t sel = arg16(0);
                pop_args(2);
                size_t si = sel >> kAhShift;
                uint32_t base = (si < ldt_.size() && ldt_[si].valid) ? ldt_[si].flat_base : 0;
                set_r16(0, static_cast<uint16_t>(base & 0xFFFF));
                set_r16(2, static_cast<uint16_t>(base >> 16));
                break;
            }
            case 187: { // SetSelectorBase(sel, dwBase) -> UINT (sel)
                uint32_t base = arg32(0);
                uint16_t sel = arg16(4);
                pop_args(6);
                size_t si = sel >> kAhShift;
                if (si < ldt_.size() && ldt_[si].valid) {
                    ldt_[si].flat_base = base;
                    // Find owning block containing `base`
                    for (const auto& [bid, blk] : blocks_) {
                        if (blk.alive && base >= blk.flat_base && base < blk.flat_base + blk.data.size()) {
                            ldt_[si].block_id = bid;
                            ldt_[si].block_offset = base - blk.flat_base;
                            uint32_t rem = static_cast<uint32_t>(blk.data.size()) - ldt_[si].block_offset;
                            ldt_[si].limit = rem >= 65536u ? 65535u : (rem > 0 ? rem - 1 : 0);
                            break;
                        }
                    }
                }
                set_r16(0, sel);
                break;
            }
            default: {
                char msg[128];
                std::snprintf(msg, sizeof(msg), "Unimplemented Win16 KERNEL ord %u", th.ordinal);
                last_error_ = msg;
                return false;
            }
        }
    } else if (th.module == "GDI") {
        if (th.ordinal == 360) { // CreatePalette(lpLogPal) -> HPALETTE
            pop_args(4);
            set_r16(0, next_gdi_handle_++);
        } else {
            char msg[128];
            std::snprintf(msg, sizeof(msg), "Unimplemented Win16 GDI ord %u", th.ordinal);
            last_error_ = msg;
            return false;
        }
    } else if (th.module == "USER") {
        if (th.ordinal == 420) { // wsprintf(LPSTR out, LPCSTR fmt, ...) — cdecl (caller cleans stack!)
            uint16_t out_off = arg16(0);
            uint16_t out_seg = arg16(2);
            uint16_t fmt_off = arg16(4);
            uint16_t fmt_seg = arg16(6);
            std::string fmt = read_cstr(fmt_seg, fmt_off, 512);
            std::string res;
            uint16_t ap = 8;
            for (size_t i = 0; i < fmt.size(); ++i) {
                if (fmt[i] != '%' || i + 1 >= fmt.size()) {
                    res.push_back(fmt[i]);
                    continue;
                }
                ++i;
                if (fmt[i] == '%') { res.push_back('%'); continue; }
                bool is_long = false;
                while (i < fmt.size() && (fmt[i] == '-' || fmt[i] == '+' || fmt[i] == '0' || fmt[i] == ' ' ||
                                          (fmt[i] >= '0' && fmt[i] <= '9') || fmt[i] == '.')) ++i;
                if (i < fmt.size() && (fmt[i] == 'l' || fmt[i] == 'L')) { is_long = true; ++i; }
                if (i >= fmt.size()) break;
                char sp = fmt[i];
                char buf[64]{};
                if (sp == 'd' || sp == 'i') {
                    if (is_long) { std::snprintf(buf, sizeof(buf), "%ld", static_cast<long>(static_cast<int32_t>(arg32(ap)))); ap += 4; }
                    else         { std::snprintf(buf, sizeof(buf), "%d", static_cast<int>(static_cast<int16_t>(arg16(ap)))); ap += 2; }
                    res += buf;
                } else if (sp == 'u') {
                    if (is_long) { std::snprintf(buf, sizeof(buf), "%lu", static_cast<unsigned long>(arg32(ap))); ap += 4; }
                    else         { std::snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(arg16(ap))); ap += 2; }
                    res += buf;
                } else if (sp == 'x' || sp == 'X') {
                    const char* cf = (sp == 'x') ? (is_long ? "%lx" : "%x") : (is_long ? "%lX" : "%X");
                    if (is_long) { std::snprintf(buf, sizeof(buf), cf, static_cast<unsigned long>(arg32(ap))); ap += 4; }
                    else         { std::snprintf(buf, sizeof(buf), cf, static_cast<unsigned>(arg16(ap))); ap += 2; }
                    res += buf;
                } else if (sp == 'c') {
                    res.push_back(static_cast<char>(arg16(ap) & 0xFF)); ap += 2;
                } else if (sp == 's') {
                    uint16_t so = arg16(ap);
                    uint16_t ss = is_long ? arg16(static_cast<uint16_t>(ap + 2)) : ds_;
                    ap += is_long ? 4 : 2;
                    res += read_cstr(ss, so, 512);
                }
            }
            write_cstr(out_seg, out_off, res);
            set_r16(0, static_cast<uint16_t>(res.size()));
        } else {
            char msg[128];
            std::snprintf(msg, sizeof(msg), "Unimplemented Win16 USER ord %u", th.ordinal);
            last_error_ = msg;
            return false;
        }
    } else if (th.module == "WIN87EM") {
        // __FPMath (ord 1): BX selects operation (0=init, 2=exit, 3=status, etc.)
        uint16_t op = get_r16(3); // BX
        if (op == 0) {
            fpu_reset();
            set_r16(0, 0);
        } else if (op == 3) {
            set_r16(0, fpu_sw_);
        } else {
            set_r16(0, 0);
        }
    } else {
        char msg[128];
        std::snprintf(msg, sizeof(msg), "Unimplemented Win16 import %s.%u", th.module.c_str(), th.ordinal);
        last_error_ = msg;
        return false;
    }

    cs_ = ret_cs;
    ip_ = ret_ip;
    return true;
}

void Win16Vm::mount_virtual_file(const std::string& name, std::vector<uint8_t> data) {
    // Store keyed by uppercase basename (e.g., "REN3O410.DAT")
    size_t sl = name.find_last_of("/\\");
    std::string base = (sl == std::string::npos) ? name : name.substr(sl + 1);
    vfs_files_[to_upper(base)] = std::move(data);
}

std::string Win16Vm::read_cstr(uint16_t seg, uint16_t off, size_t max_len) const {
    std::string out;
    if (seg == 0) return out;
    for (size_t i = 0; i < max_len; ++i) {
        uint8_t c = read8(seg, static_cast<uint16_t>(off + i));
        if (c == 0) break;
        out.push_back(static_cast<char>(c));
    }
    return out;
}

void Win16Vm::write_cstr(uint16_t seg, uint16_t off, const std::string& s) {
    if (seg == 0) return;
    for (size_t i = 0; i < s.size(); ++i) {
        write8(seg, static_cast<uint16_t>(off + i), static_cast<uint8_t>(s[i]));
    }
    write8(seg, static_cast<uint16_t>(off + s.size()), 0);
}

uint16_t Win16Vm::vfs_open(const std::string& path) {
    size_t sl = path.find_last_of("/\\");
    std::string key = to_upper((sl == std::string::npos) ? path : path.substr(sl + 1));
    if (vfs_files_.find(key) == vfs_files_.end()) return 0xFFFF;
    uint16_t h = next_vfs_handle_++;
    if (next_vfs_handle_ >= 0x7000) next_vfs_handle_ = 16;
    vfs_handles_[h] = VirtualOpenFile{key, 0, true};
    return h;
}

int32_t Win16Vm::vfs_seek(uint16_t handle, int32_t offset, int origin) {
    auto hit = vfs_handles_.find(handle);
    if (hit == vfs_handles_.end() || !hit->second.open) return -1;
    auto fit = vfs_files_.find(hit->second.key);
    if (fit == vfs_files_.end()) return -1;
    int64_t sz = static_cast<int64_t>(fit->second.size());
    int64_t np = 0;
    if (origin == 0) np = offset;
    else if (origin == 1) np = static_cast<int64_t>(hit->second.pos) + offset;
    else if (origin == 2) np = sz + offset;
    else return -1;
    if (np < 0) np = 0;
    if (np > sz) np = sz;
    hit->second.pos = static_cast<uint64_t>(np);
    return static_cast<int32_t>(np);
}

uint32_t Win16Vm::vfs_read(uint16_t handle, uint16_t seg, uint16_t off, uint32_t count) {
    auto hit = vfs_handles_.find(handle);
    if (hit == vfs_handles_.end() || !hit->second.open) return 0xFFFFFFFFu;
    auto fit = vfs_files_.find(hit->second.key);
    if (fit == vfs_files_.end()) return 0xFFFFFFFFu;
    const auto& data = fit->second;
    if (hit->second.pos >= data.size()) return 0;
    uint32_t avail = static_cast<uint32_t>(data.size() - hit->second.pos);
    uint32_t n = std::min(count, avail);
    const uint8_t* src = data.data() + hit->second.pos;
    // Support huge reads crossing 64KB selector boundaries via kAhIncr
    uint16_t cseg = seg;
    uint32_t coff = off;
    uint32_t rem = n;
    size_t spos = 0;
    while (rem > 0) {
        uint32_t chunk = std::min<uint32_t>(rem, 65536u - coff);
        uint8_t* dst = resolve_ptr(cseg, static_cast<uint16_t>(coff), chunk);
        if (dst) {
            std::memcpy(dst, src + spos, chunk);
        } else {
            for (uint32_t i = 0; i < chunk; ++i) {
                write8(cseg, static_cast<uint16_t>(coff + i), src[spos + i]);
            }
        }
        spos += chunk;
        rem -= chunk;
        coff += chunk;
        if (coff >= 65536u) {
            coff -= 65536u;
            cseg = static_cast<uint16_t>(cseg + kAhIncr);
        }
    }
    hit->second.pos += n;
    return n;
}

bool Win16Vm::vfs_close(uint16_t handle) {
    auto hit = vfs_handles_.find(handle);
    if (hit == vfs_handles_.end() || !hit->second.open) return false;
    vfs_handles_.erase(hit);
    return true;
}

bool Win16Vm::handle_dos_int21() {
    uint8_t ah = get_r8(4); // AH
    switch (ah) {
        case 0x30: // Get DOS version
            set_r16(0, 0x0006); // DOS 6.0
            set_r16(3, 0x0000);
            set_r16(1, 0x0000);
            set_flag(kCF, false);
            return true;
        case 0x25: // Set interrupt vector (ignore)
            set_flag(kCF, false);
            return true;
        case 0x35: // Get interrupt vector -> ES:BX = 0:0
            es_ = 0;
            set_r16(3, 0);
            set_flag(kCF, false);
            return true;
        case 0x3D: { // Open file (DS:DX = path)
            std::string p = read_cstr(ds_, get_r16(2));
            uint16_t h = vfs_open(p);
            if (h == 0xFFFF) { set_flag(kCF, true); set_r16(0, 2); }
            else { set_flag(kCF, false); set_r16(0, h); }
            return true;
        }
        case 0x3E: { // Close file (BX = handle)
            bool ok = vfs_close(get_r16(3));
            set_flag(kCF, !ok);
            if (!ok) set_r16(0, 6);
            return true;
        }
        case 0x3F: { // Read file (BX = handle, CX = count, DS:DX = buf)
            uint32_t got = vfs_read(get_r16(3), ds_, get_r16(2), get_r16(1));
            if (got == 0xFFFFFFFFu) { set_flag(kCF, true); set_r16(0, 6); }
            else { set_flag(kCF, false); set_r16(0, static_cast<uint16_t>(got)); }
            return true;
        }
        case 0x42: { // Lseek (AL = origin, BX = handle, CX:DX = offset)
            int32_t off = static_cast<int32_t>((static_cast<uint32_t>(get_r16(1)) << 16) | get_r16(2));
            int32_t res = vfs_seek(get_r16(3), off, static_cast<int>(get_r8(0)));
            if (res < 0) { set_flag(kCF, true); set_r16(0, 6); }
            else {
                set_flag(kCF, false);
                set_r16(0, static_cast<uint16_t>(res & 0xFFFF));
                set_r16(2, static_cast<uint16_t>((static_cast<uint32_t>(res) >> 16) & 0xFFFF));
            }
            return true;
        }
        default:
            set_flag(kCF, true);
            set_r16(0, 1);
            return true;
    }
}

// ============================================================================
// x86-16 / 386 / x87 CPU Core
// ============================================================================

uint8_t Win16Vm::fetch8() {
    return read8(cs_, ip_++);
}
uint16_t Win16Vm::fetch16() {
    uint16_t v = read16(cs_, ip_);
    ip_ = static_cast<uint16_t>(ip_ + 2);
    return v;
}
uint32_t Win16Vm::fetch32() {
    uint32_t v = read32(cs_, ip_);
    ip_ = static_cast<uint16_t>(ip_ + 4);
    return v;
}

uint8_t Win16Vm::get_r8(int r) const {
    if (r < 4) return static_cast<uint8_t>(gpr_[r] & 0xFF);
    return static_cast<uint8_t>((gpr_[r - 4] >> 8) & 0xFF);
}
void Win16Vm::set_r8(int r, uint8_t v) {
    if (r < 4) gpr_[r] = (gpr_[r] & ~0xFFu) | v;
    else gpr_[r - 4] = (gpr_[r - 4] & ~0xFF00u) | (static_cast<uint32_t>(v) << 8);
}
uint16_t Win16Vm::get_r16(int r) const {
    return static_cast<uint16_t>(gpr_[r] & 0xFFFF);
}
void Win16Vm::set_r16(int r, uint16_t v) {
    gpr_[r] = (gpr_[r] & ~0xFFFFu) | v;
}
uint32_t Win16Vm::get_r32(int r) const {
    return gpr_[r];
}
void Win16Vm::set_r32(int r, uint32_t v) {
    gpr_[r] = v;
}
uint16_t Win16Vm::get_sreg(int r) const {
    switch (r & 7) {
        case 0: return es_;
        case 1: return cs_;
        case 2: return ss_;
        case 3: return ds_;
        case 4: return fs_;
        case 5: return gs_;
        default: return ds_;
    }
}
void Win16Vm::set_sreg(int r, uint16_t v) {
    switch (r & 7) {
        case 0: es_ = v; break;
        case 1: cs_ = v; break;
        case 2: ss_ = v; break;
        case 3: ds_ = v; break;
        case 4: fs_ = v; break;
        case 5: gs_ = v; break;
        default: break;
    }
}

uint16_t Win16Vm::effective_seg(int seg_override, uint16_t default_seg) const {
    return (seg_override >= 0) ? get_sreg(seg_override) : default_seg;
}

Win16Vm::ModRm Win16Vm::decode_modrm(bool addr32, int seg_override) {
    uint8_t b = fetch8();
    ModRm m{};
    m.mod = (b >> 6) & 3;
    m.reg = (b >> 3) & 7;
    m.rm  = b & 7;
    if (m.mod == 3) {
        m.is_mem = false;
        return m;
    }
    m.is_mem = true;

    if (!addr32) {
        uint16_t ea = 0;
        uint16_t dseg = ds_;
        if (m.mod == 0 && m.rm == 6) {
            ea = fetch16();
        } else {
            switch (m.rm) {
                case 0: ea = static_cast<uint16_t>(get_r16(3) + get_r16(6)); break; // BX+SI
                case 1: ea = static_cast<uint16_t>(get_r16(3) + get_r16(7)); break; // BX+DI
                case 2: ea = static_cast<uint16_t>(get_r16(5) + get_r16(6)); dseg = ss_; break; // BP+SI
                case 3: ea = static_cast<uint16_t>(get_r16(5) + get_r16(7)); dseg = ss_; break; // BP+DI
                case 4: ea = get_r16(6); break; // SI
                case 5: ea = get_r16(7); break; // DI
                case 6: ea = get_r16(5); dseg = ss_; break; // BP
                case 7: ea = get_r16(3); break; // BX
            }
            if (m.mod == 1) {
                ea = static_cast<uint16_t>(ea + static_cast<int8_t>(fetch8()));
            } else if (m.mod == 2) {
                ea = static_cast<uint16_t>(ea + fetch16());
            }
        }
        m.seg = effective_seg(seg_override, dseg);
        m.off = ea;
    } else {
        // 32-bit addressing mode (with SIB if rm == 4)
        uint32_t ea = 0;
        uint16_t dseg = ds_;
        if (m.rm == 4) {
            uint8_t sib = fetch8();
            int scale = (sib >> 6) & 3;
            int index = (sib >> 3) & 7;
            int base  = sib & 7;
            if (base == 5 && m.mod == 0) {
                ea = fetch32();
            } else {
                ea = get_r32(base);
                if (base == 4 || base == 5) dseg = ss_;
            }
            if (index != 4) {
                ea += get_r32(index) << scale;
            }
        } else if (m.mod == 0 && m.rm == 5) {
            ea = fetch32();
        } else {
            ea = get_r32(m.rm);
            if (m.rm == 4 || m.rm == 5) dseg = ss_;
        }
        if (m.mod == 1) ea += static_cast<int32_t>(static_cast<int8_t>(fetch8()));
        else if (m.mod == 2) ea += fetch32();
        m.seg = effective_seg(seg_override, dseg);
        m.off = static_cast<uint16_t>(ea & 0xFFFF);
    }
    return m;
}

uint8_t Win16Vm::rd_rm8(const ModRm& m) const { return m.is_mem ? read8(m.seg, m.off) : get_r8(m.rm); }
void Win16Vm::wr_rm8(const ModRm& m, uint8_t v) { if (m.is_mem) write8(m.seg, m.off, v); else set_r8(m.rm, v); }
uint16_t Win16Vm::rd_rm16(const ModRm& m) const { return m.is_mem ? read16(m.seg, m.off) : get_r16(m.rm); }
void Win16Vm::wr_rm16(const ModRm& m, uint16_t v) { if (m.is_mem) write16(m.seg, m.off, v); else set_r16(m.rm, v); }
uint32_t Win16Vm::rd_rm32(const ModRm& m) const { return m.is_mem ? read32(m.seg, m.off) : get_r32(m.rm); }
void Win16Vm::wr_rm32(const ModRm& m, uint32_t v) { if (m.is_mem) write32(m.seg, m.off, v); else set_r32(m.rm, v); }

void Win16Vm::push16(uint16_t v) {
    uint16_t sp = static_cast<uint16_t>(get_r16(4) - 2);
    set_r16(4, sp);
    write16(ss_, sp, v);
}
uint16_t Win16Vm::pop16() {
    uint16_t sp = get_r16(4);
    uint16_t v = read16(ss_, sp);
    set_r16(4, static_cast<uint16_t>(sp + 2));
    return v;
}
void Win16Vm::push32(uint32_t v) {
    uint16_t sp = static_cast<uint16_t>(get_r16(4) - 4);
    set_r16(4, sp);
    write32(ss_, sp, v);
}
uint32_t Win16Vm::pop32() {
    uint16_t sp = get_r16(4);
    uint32_t v = read32(ss_, sp);
    set_r16(4, static_cast<uint16_t>(sp + 4));
    return v;
}

void Win16Vm::update_zsp8(uint8_t r) {
    set_flag(kZF, r == 0);
    set_flag(kSF, (r & 0x80) != 0);
    set_flag(kPF, parity8(r));
}
void Win16Vm::update_zsp16(uint16_t r) {
    set_flag(kZF, r == 0);
    set_flag(kSF, (r & 0x8000) != 0);
    set_flag(kPF, parity8(static_cast<uint8_t>(r)));
}
void Win16Vm::update_zsp32(uint32_t r) {
    set_flag(kZF, r == 0);
    set_flag(kSF, (r & 0x80000000u) != 0);
    set_flag(kPF, parity8(static_cast<uint8_t>(r)));
}

uint8_t Win16Vm::alu8(int op, uint8_t a, uint8_t b) {
    uint32_t c = get_flag(kCF) ? 1u : 0u;
    uint32_t res = 0;
    switch (op & 7) {
        case 0: // ADD
            res = static_cast<uint32_t>(a) + b;
            set_flag(kCF, res > 0xFF);
            set_flag(kOF, ((~(a ^ b) & (a ^ res)) & 0x80) != 0);
            set_flag(kAF, ((a ^ b ^ res) & 0x10) != 0);
            update_zsp8(static_cast<uint8_t>(res));
            return static_cast<uint8_t>(res);
        case 1: // OR
            res = a | b;
            set_flag(kCF, false); set_flag(kOF, false);
            update_zsp8(static_cast<uint8_t>(res));
            return static_cast<uint8_t>(res);
        case 2: // ADC
            res = static_cast<uint32_t>(a) + b + c;
            set_flag(kCF, res > 0xFF);
            set_flag(kOF, ((~(a ^ b) & (a ^ res)) & 0x80) != 0);
            set_flag(kAF, ((a ^ b ^ res) & 0x10) != 0);
            update_zsp8(static_cast<uint8_t>(res));
            return static_cast<uint8_t>(res);
        case 3: // SBB
            res = static_cast<uint32_t>(a) - b - c;
            set_flag(kCF, static_cast<uint32_t>(a) < static_cast<uint32_t>(b) + c);
            set_flag(kOF, (((a ^ b) & (a ^ res)) & 0x80) != 0);
            set_flag(kAF, ((a ^ b ^ res) & 0x10) != 0);
            update_zsp8(static_cast<uint8_t>(res));
            return static_cast<uint8_t>(res);
        case 4: // AND
            res = a & b;
            set_flag(kCF, false); set_flag(kOF, false);
            update_zsp8(static_cast<uint8_t>(res));
            return static_cast<uint8_t>(res);
        case 5: // SUB
        case 7: // CMP
            res = static_cast<uint32_t>(a) - b;
            set_flag(kCF, a < b);
            set_flag(kOF, (((a ^ b) & (a ^ res)) & 0x80) != 0);
            set_flag(kAF, ((a ^ b ^ res) & 0x10) != 0);
            update_zsp8(static_cast<uint8_t>(res));
            return (op == 7) ? a : static_cast<uint8_t>(res);
        case 6: // XOR
            res = a ^ b;
            set_flag(kCF, false); set_flag(kOF, false);
            update_zsp8(static_cast<uint8_t>(res));
            return static_cast<uint8_t>(res);
    }
    return a;
}

uint16_t Win16Vm::alu16(int op, uint16_t a, uint16_t b) {
    uint32_t c = get_flag(kCF) ? 1u : 0u;
    uint32_t res = 0;
    switch (op & 7) {
        case 0: // ADD
            res = static_cast<uint32_t>(a) + b;
            set_flag(kCF, res > 0xFFFF);
            set_flag(kOF, ((~(a ^ b) & (a ^ res)) & 0x8000) != 0);
            set_flag(kAF, ((a ^ b ^ res) & 0x10) != 0);
            update_zsp16(static_cast<uint16_t>(res));
            return static_cast<uint16_t>(res);
        case 1: // OR
            res = a | b;
            set_flag(kCF, false); set_flag(kOF, false);
            update_zsp16(static_cast<uint16_t>(res));
            return static_cast<uint16_t>(res);
        case 2: // ADC
            res = static_cast<uint32_t>(a) + b + c;
            set_flag(kCF, res > 0xFFFF);
            set_flag(kOF, ((~(a ^ b) & (a ^ res)) & 0x8000) != 0);
            set_flag(kAF, ((a ^ b ^ res) & 0x10) != 0);
            update_zsp16(static_cast<uint16_t>(res));
            return static_cast<uint16_t>(res);
        case 3: // SBB
            res = static_cast<uint32_t>(a) - b - c;
            set_flag(kCF, static_cast<uint32_t>(a) < static_cast<uint32_t>(b) + c);
            set_flag(kOF, (((a ^ b) & (a ^ res)) & 0x8000) != 0);
            set_flag(kAF, ((a ^ b ^ res) & 0x10) != 0);
            update_zsp16(static_cast<uint16_t>(res));
            return static_cast<uint16_t>(res);
        case 4: // AND
            res = a & b;
            set_flag(kCF, false); set_flag(kOF, false);
            update_zsp16(static_cast<uint16_t>(res));
            return static_cast<uint16_t>(res);
        case 5: // SUB
        case 7: // CMP
            res = static_cast<uint32_t>(a) - b;
            set_flag(kCF, a < b);
            set_flag(kOF, (((a ^ b) & (a ^ res)) & 0x8000) != 0);
            set_flag(kAF, ((a ^ b ^ res) & 0x10) != 0);
            update_zsp16(static_cast<uint16_t>(res));
            return (op == 7) ? a : static_cast<uint16_t>(res);
        case 6: // XOR
            res = a ^ b;
            set_flag(kCF, false); set_flag(kOF, false);
            update_zsp16(static_cast<uint16_t>(res));
            return static_cast<uint16_t>(res);
    }
    return a;
}

uint32_t Win16Vm::alu32(int op, uint32_t a, uint32_t b) {
    uint64_t c = get_flag(kCF) ? 1ull : 0ull;
    uint64_t res = 0;
    switch (op & 7) {
        case 0:
            res = static_cast<uint64_t>(a) + b;
            set_flag(kCF, res > 0xFFFFFFFFull);
            set_flag(kOF, ((~(a ^ b) & (a ^ static_cast<uint32_t>(res))) & 0x80000000u) != 0);
            update_zsp32(static_cast<uint32_t>(res));
            return static_cast<uint32_t>(res);
        case 1:
            res = a | b;
            set_flag(kCF, false); set_flag(kOF, false);
            update_zsp32(static_cast<uint32_t>(res));
            return static_cast<uint32_t>(res);
        case 2:
            res = static_cast<uint64_t>(a) + b + c;
            set_flag(kCF, res > 0xFFFFFFFFull);
            set_flag(kOF, ((~(a ^ b) & (a ^ static_cast<uint32_t>(res))) & 0x80000000u) != 0);
            update_zsp32(static_cast<uint32_t>(res));
            return static_cast<uint32_t>(res);
        case 3:
            res = static_cast<uint64_t>(a) - b - c;
            set_flag(kCF, static_cast<uint64_t>(a) < static_cast<uint64_t>(b) + c);
            set_flag(kOF, (((a ^ b) & (a ^ static_cast<uint32_t>(res))) & 0x80000000u) != 0);
            update_zsp32(static_cast<uint32_t>(res));
            return static_cast<uint32_t>(res);
        case 4:
            res = a & b;
            set_flag(kCF, false); set_flag(kOF, false);
            update_zsp32(static_cast<uint32_t>(res));
            return static_cast<uint32_t>(res);
        case 5:
        case 7:
            res = static_cast<uint64_t>(a) - b;
            set_flag(kCF, a < b);
            set_flag(kOF, (((a ^ b) & (a ^ static_cast<uint32_t>(res))) & 0x80000000u) != 0);
            update_zsp32(static_cast<uint32_t>(res));
            return (op == 7) ? a : static_cast<uint32_t>(res);
        case 6:
            res = a ^ b;
            set_flag(kCF, false); set_flag(kOF, false);
            update_zsp32(static_cast<uint32_t>(res));
            return static_cast<uint32_t>(res);
    }
    return a;
}

bool Win16Vm::eval_cc(int cc) const {
    bool res = false;
    switch (cc & 0x0E) {
        case 0x0: res = get_flag(kOF); break;
        case 0x2: res = get_flag(kCF); break;
        case 0x4: res = get_flag(kZF); break;
        case 0x6: res = get_flag(kCF) || get_flag(kZF); break;
        case 0x8: res = get_flag(kSF); break;
        case 0xA: res = get_flag(kPF); break;
        case 0xC: res = get_flag(kSF) != get_flag(kOF); break;
        case 0xE: res = get_flag(kZF) || (get_flag(kSF) != get_flag(kOF)); break;
    }
    return (cc & 1) ? !res : res;
}

bool Win16Vm::run_until_return(uint64_t max_steps) {
    for (uint64_t s = 0; s < max_steps; ++s) {
        if (cs_ == kRetSeg) return true;
        if (cs_ == kThunkSeg) {
            if (!dispatch_thunk(ip_)) return false;
            continue;
        }
        if (!step()) return false;
    }
    last_error_ = "Win16Vm step limit exceeded";
    return false;
}

bool Win16Vm::exec_0f(bool op32, bool addr32, int seg_override) {
    uint8_t op = fetch8();
    // Jcc rel16/rel32 (0x80..0x8F)
    if (op >= 0x80 && op <= 0x8F) {
        int32_t rel = op32 ? static_cast<int32_t>(fetch32()) : static_cast<int16_t>(fetch16());
        if (eval_cc(op & 0x0F)) ip_ = static_cast<uint16_t>(ip_ + rel);
        return true;
    }
    // SETcc r/m8 (0x90..0x9F)
    if (op >= 0x90 && op <= 0x9F) {
        auto m = decode_modrm(addr32, seg_override);
        wr_rm8(m, eval_cc(op & 0x0F) ? 1 : 0);
        return true;
    }
    switch (op) {
        case 0xA0: push16(fs_); return true;
        case 0xA1: fs_ = pop16(); return true;
        case 0xA8: push16(gs_); return true;
        case 0xA9: gs_ = pop16(); return true;
        case 0xA4: case 0xA5: { // SHLD r/m, r, imm8/CL
            auto m = decode_modrm(addr32, seg_override);
            uint8_t cnt = (op == 0xA4) ? fetch8() : get_r8(1);
            cnt &= 31;
            if (cnt) {
                if (!op32) {
                    uint32_t combined = (static_cast<uint32_t>(rd_rm16(m)) << 16) | get_r16(m.reg);
                    uint16_t res = static_cast<uint16_t>((combined << cnt) >> 16);
                    set_flag(kCF, ((combined >> (32 - cnt)) & 1) != 0);
                    wr_rm16(m, res);
                    update_zsp16(res);
                } else {
                    uint64_t combined = (static_cast<uint64_t>(rd_rm32(m)) << 32) | get_r32(m.reg);
                    uint32_t res = static_cast<uint32_t>((combined << cnt) >> 32);
                    set_flag(kCF, ((combined >> (64 - cnt)) & 1) != 0);
                    wr_rm32(m, res);
                    update_zsp32(res);
                }
            }
            return true;
        }
        case 0xAC: case 0xAD: { // SHRD r/m, r, imm8/CL
            auto m = decode_modrm(addr32, seg_override);
            uint8_t cnt = (op == 0xAC) ? fetch8() : get_r8(1);
            cnt &= 31;
            if (cnt) {
                if (!op32) {
                    uint32_t combined = (static_cast<uint32_t>(get_r16(m.reg)) << 16) | rd_rm16(m);
                    uint16_t res = static_cast<uint16_t>(combined >> cnt);
                    set_flag(kCF, ((combined >> (cnt - 1)) & 1) != 0);
                    wr_rm16(m, res);
                    update_zsp16(res);
                } else {
                    uint64_t combined = (static_cast<uint64_t>(get_r32(m.reg)) << 32) | rd_rm32(m);
                    uint32_t res = static_cast<uint32_t>(combined >> cnt);
                    set_flag(kCF, ((combined >> (cnt - 1)) & 1) != 0);
                    wr_rm32(m, res);
                    update_zsp32(res);
                }
            }
            return true;
        }
        case 0xAF: { // IMUL r, r/m
            auto m = decode_modrm(addr32, seg_override);
            if (!op32) {
                int32_t prod = static_cast<int32_t>(static_cast<int16_t>(get_r16(m.reg))) *
                               static_cast<int32_t>(static_cast<int16_t>(rd_rm16(m)));
                set_r16(m.reg, static_cast<uint16_t>(prod));
                bool ov = (prod != static_cast<int16_t>(prod));
                set_flag(kCF, ov); set_flag(kOF, ov);
            } else {
                int64_t prod = static_cast<int64_t>(static_cast<int32_t>(get_r32(m.reg))) *
                               static_cast<int64_t>(static_cast<int32_t>(rd_rm32(m)));
                set_r32(m.reg, static_cast<uint32_t>(prod));
                bool ov = (prod != static_cast<int32_t>(prod));
                set_flag(kCF, ov); set_flag(kOF, ov);
            }
            return true;
        }
        case 0xB6: { // MOVZX r16/32, r/m8
            auto m = decode_modrm(addr32, seg_override);
            uint8_t v = rd_rm8(m);
            if (!op32) set_r16(m.reg, v); else set_r32(m.reg, v);
            return true;
        }
        case 0xB7: { // MOVZX r32, r/m16
            auto m = decode_modrm(addr32, seg_override);
            uint16_t v = rd_rm16(m);
            if (!op32) set_r16(m.reg, v); else set_r32(m.reg, v);
            return true;
        }
        case 0xBE: { // MOVSX r16/32, r/m8
            auto m = decode_modrm(addr32, seg_override);
            int8_t v = static_cast<int8_t>(rd_rm8(m));
            if (!op32) set_r16(m.reg, static_cast<uint16_t>(static_cast<int16_t>(v)));
            else set_r32(m.reg, static_cast<uint32_t>(static_cast<int32_t>(v)));
            return true;
        }
        case 0xBF: { // MOVSX r32, r/m16
            auto m = decode_modrm(addr32, seg_override);
            int16_t v = static_cast<int16_t>(rd_rm16(m));
            if (!op32) set_r16(m.reg, static_cast<uint16_t>(v));
            else set_r32(m.reg, static_cast<uint32_t>(static_cast<int32_t>(v)));
            return true;
        }
        case 0xBC: { // BSF
            auto m = decode_modrm(addr32, seg_override);
            uint32_t v = op32 ? rd_rm32(m) : rd_rm16(m);
            if (v == 0) { set_flag(kZF, true); }
            else {
                set_flag(kZF, false);
                uint32_t b = 0;
                while (((v >> b) & 1) == 0) ++b;
                if (op32) set_r32(m.reg, b); else set_r16(m.reg, static_cast<uint16_t>(b));
            }
            return true;
        }
        case 0xBD: { // BSR
            auto m = decode_modrm(addr32, seg_override);
            uint32_t v = op32 ? rd_rm32(m) : rd_rm16(m);
            if (v == 0) { set_flag(kZF, true); }
            else {
                set_flag(kZF, false);
                uint32_t b = op32 ? 31 : 15;
                while (((v >> b) & 1) == 0) --b;
                if (op32) set_r32(m.reg, b); else set_r16(m.reg, static_cast<uint16_t>(b));
            }
            return true;
        }
        default: {
            char msg[128];
            std::snprintf(msg, sizeof(msg), "Unimplemented 0F %02X at %04X:%04X", op, cs_, ip_);
            last_error_ = msg;
            return false;
        }
    }
}

bool Win16Vm::exec_fpu(uint8_t esc, bool addr32, int seg_override) {
    auto m = decode_modrm(addr32, seg_override);
    auto fpu_cmp = [&](double a, double b) {
        fpu_sw_ &= ~0x4500u;
        if (std::isnan(a) || std::isnan(b)) fpu_sw_ |= 0x4500u;
        else if (a < b) fpu_sw_ |= 0x0100u;
        else if (a == b) fpu_sw_ |= 0x4000u;
    };
    auto rd_f32 = [&](uint16_t seg, uint16_t off) -> double {
        uint32_t u = read32(seg, off);
        float f = 0; std::memcpy(&f, &u, 4);
        return static_cast<double>(f);
    };
    auto wr_f32 = [&](uint16_t seg, uint16_t off, double v) {
        float f = static_cast<float>(v);
        uint32_t u = 0; std::memcpy(&u, &f, 4);
        write32(seg, off, u);
    };
    auto rd_f64 = [&](uint16_t seg, uint16_t off) -> double {
        uint64_t u = static_cast<uint64_t>(read32(seg, off)) |
                     (static_cast<uint64_t>(read32(seg, static_cast<uint16_t>(off + 4))) << 32);
        double d = 0; std::memcpy(&d, &u, 8);
        return d;
    };
    auto wr_f64 = [&](uint16_t seg, uint16_t off, double v) {
        uint64_t u = 0; std::memcpy(&u, &v, 8);
        write32(seg, off, static_cast<uint32_t>(u & 0xFFFFFFFFu));
        write32(seg, static_cast<uint16_t>(off + 4), static_cast<uint32_t>(u >> 32));
    };
    auto fpu_round = [&](double v) -> int64_t {
        int rc = (fpu_cw_ >> 10) & 3;
        if (rc == 0) return static_cast<int64_t>(std::nearbyint(v));
        if (rc == 1) return static_cast<int64_t>(std::floor(v));
        if (rc == 2) return static_cast<int64_t>(std::ceil(v));
        return static_cast<int64_t>(std::trunc(v));
    };

    switch (esc) {
        case 0xD8: { // float32 mem ops OR reg ops with ST(i)
            double b = m.is_mem ? rd_f32(m.seg, m.off) : fpu_st(m.rm);
            switch (m.reg) {
                case 0: fpu_st(0) += b; break;
                case 1: fpu_st(0) *= b; break;
                case 2: fpu_cmp(fpu_st(0), b); break;
                case 3: fpu_cmp(fpu_st(0), b); fpu_pop(); break;
                case 4: fpu_st(0) -= b; break;
                case 5: fpu_st(0) = b - fpu_st(0); break;
                case 6: fpu_st(0) /= b; break;
                case 7: fpu_st(0) = b / fpu_st(0); break;
            }
            return true;
        }
        case 0xD9: {
            if (m.is_mem) {
                switch (m.reg) {
                    case 0: fpu_push(rd_f32(m.seg, m.off)); break;
                    case 2: wr_f32(m.seg, m.off, fpu_st(0)); break;
                    case 3: wr_f32(m.seg, m.off, fpu_pop()); break;
                    case 5: fpu_cw_ = read16(m.seg, m.off); break;
                    case 7: write16(m.seg, m.off, fpu_cw_); break;
                    default: break;
                }
            } else {
                uint8_t sub = static_cast<uint8_t>((m.reg << 3) | m.rm);
                if (m.reg == 0) fpu_push(fpu_st(m.rm)); // FLD ST(i)
                else if (m.reg == 1) std::swap(fpu_st(0), fpu_st(m.rm)); // FXCH
                else if (sub == 0x10) {} // FNOP
                else if (sub == 0x20) fpu_st(0) = -fpu_st(0); // FCHS
                else if (sub == 0x21) fpu_st(0) = std::fabs(fpu_st(0)); // FABS
                else if (sub == 0x24) fpu_cmp(fpu_st(0), 0.0); // FTST
                else if (sub == 0x28) fpu_push(1.0); // FLD1
                else if (sub == 0x2B) fpu_push(3.14159265358979323846); // FLDPI
                else if (sub == 0x2E) fpu_push(0.0); // FLDZ
                else if (sub == 0x3A) fpu_st(0) = std::sqrt(fpu_st(0)); // FSQRT
                else if (sub == 0x3C) fpu_st(0) = static_cast<double>(fpu_round(fpu_st(0))); // FRNDINT
                else if (sub == 0x3E) fpu_st(0) = std::sin(fpu_st(0));
                else if (sub == 0x3F) fpu_st(0) = std::cos(fpu_st(0));
            }
            return true;
        }
        case 0xDA: {
            if (m.is_mem) {
                double b = static_cast<double>(static_cast<int32_t>(read32(m.seg, m.off)));
                switch (m.reg) {
                    case 0: fpu_st(0) += b; break;
                    case 1: fpu_st(0) *= b; break;
                    case 2: fpu_cmp(fpu_st(0), b); break;
                    case 3: fpu_cmp(fpu_st(0), b); fpu_pop(); break;
                    case 4: fpu_st(0) -= b; break;
                    case 5: fpu_st(0) = b - fpu_st(0); break;
                    case 6: fpu_st(0) /= b; break;
                    case 7: fpu_st(0) = b / fpu_st(0); break;
                }
            } else if (m.reg == 5 && m.rm == 1) { // FUCOMPP
                fpu_cmp(fpu_st(0), fpu_st(1));
                fpu_pop(); fpu_pop();
            }
            return true;
        }
        case 0xDB: {
            if (m.is_mem) {
                switch (m.reg) {
                    case 0: fpu_push(static_cast<double>(static_cast<int32_t>(read32(m.seg, m.off)))); break; // FILD m32
                    case 2: write32(m.seg, m.off, static_cast<uint32_t>(static_cast<int32_t>(fpu_round(fpu_st(0))))); break; // FIST m32
                    case 3: write32(m.seg, m.off, static_cast<uint32_t>(static_cast<int32_t>(fpu_round(fpu_pop())))); break; // FISTP m32
                    case 5: fpu_push(fpu_read_ext80(m.seg, m.off)); break; // FLD m80
                    case 7: fpu_write_ext80(m.seg, m.off, fpu_pop()); break; // FSTP m80
                    default: break;
                }
            } else if (m.reg == 4 && m.rm == 3) {
                fpu_reset(); // FNINIT
            }
            return true;
        }
        case 0xDC: {
            if (m.is_mem) {
                double b = rd_f64(m.seg, m.off);
                switch (m.reg) {
                    case 0: fpu_st(0) += b; break;
                    case 1: fpu_st(0) *= b; break;
                    case 2: fpu_cmp(fpu_st(0), b); break;
                    case 3: fpu_cmp(fpu_st(0), b); fpu_pop(); break;
                    case 4: fpu_st(0) -= b; break;
                    case 5: fpu_st(0) = b - fpu_st(0); break;
                    case 6: fpu_st(0) /= b; break;
                    case 7: fpu_st(0) = b / fpu_st(0); break;
                }
            } else {
                double a = fpu_st(0);
                switch (m.reg) {
                    case 0: fpu_st(m.rm) += a; break;
                    case 1: fpu_st(m.rm) *= a; break;
                    case 4: fpu_st(m.rm) = a - fpu_st(m.rm); break; // FSUBR ST(i), ST(0)
                    case 5: fpu_st(m.rm) -= a; break;               // FSUB ST(i), ST(0)
                    case 6: fpu_st(m.rm) = a / fpu_st(m.rm); break; // FDIVR ST(i), ST(0)
                    case 7: fpu_st(m.rm) /= a; break;               // FDIV ST(i), ST(0)
                    default: break;
                }
            }
            return true;
        }
        case 0xDD: {
            if (m.is_mem) {
                switch (m.reg) {
                    case 0: fpu_push(rd_f64(m.seg, m.off)); break;
                    case 2: wr_f64(m.seg, m.off, fpu_st(0)); break;
                    case 3: wr_f64(m.seg, m.off, fpu_pop()); break;
                    case 7: write16(m.seg, m.off, static_cast<uint16_t>((fpu_sw_ & ~0x3800u) | ((fpu_top_ & 7) << 11))); break;
                    default: break;
                }
            } else {
                switch (m.reg) {
                    case 0: break; // FFREE
                    case 2: fpu_st(m.rm) = fpu_st(0); break; // FST ST(i)
                    case 3: fpu_st(m.rm) = fpu_st(0); fpu_pop(); break; // FSTP ST(i)
                    case 4: fpu_cmp(fpu_st(0), fpu_st(m.rm)); break; // FUCOM
                    case 5: fpu_cmp(fpu_st(0), fpu_st(m.rm)); fpu_pop(); break; // FUCOMP
                    default: break;
                }
            }
            return true;
        }
        case 0xDE: {
            if (m.is_mem) {
                double b = static_cast<double>(static_cast<int16_t>(read16(m.seg, m.off)));
                switch (m.reg) {
                    case 0: fpu_st(0) += b; break;
                    case 1: fpu_st(0) *= b; break;
                    case 2: fpu_cmp(fpu_st(0), b); break;
                    case 3: fpu_cmp(fpu_st(0), b); fpu_pop(); break;
                    case 4: fpu_st(0) -= b; break;
                    case 5: fpu_st(0) = b - fpu_st(0); break;
                    case 6: fpu_st(0) /= b; break;
                    case 7: fpu_st(0) = b / fpu_st(0); break;
                }
            } else {
                double a = fpu_st(0);
                switch (m.reg) {
                    case 0: fpu_st(m.rm) += a; fpu_pop(); break;
                    case 1: fpu_st(m.rm) *= a; fpu_pop(); break;
                    case 3: if (m.rm == 1) { fpu_cmp(fpu_st(0), fpu_st(1)); fpu_pop(); fpu_pop(); } break; // FCOMPP
                    case 4: fpu_st(m.rm) = a - fpu_st(m.rm); fpu_pop(); break; // FSUBRP
                    case 5: fpu_st(m.rm) -= a; fpu_pop(); break;               // FSUBP
                    case 6: fpu_st(m.rm) = a / fpu_st(m.rm); fpu_pop(); break; // FDIVRP
                    case 7: fpu_st(m.rm) /= a; fpu_pop(); break;               // FDIVP
                    default: break;
                }
            }
            return true;
        }
        case 0xDF: {
            if (m.is_mem) {
                switch (m.reg) {
                    case 0: fpu_push(static_cast<double>(static_cast<int16_t>(read16(m.seg, m.off)))); break; // FILD m16
                    case 2: write16(m.seg, m.off, static_cast<uint16_t>(static_cast<int16_t>(fpu_round(fpu_st(0))))); break; // FIST m16
                    case 3: write16(m.seg, m.off, static_cast<uint16_t>(static_cast<int16_t>(fpu_round(fpu_pop())))); break; // FISTP m16
                    case 5: { // FILD m64
                        uint64_t u = static_cast<uint64_t>(read32(m.seg, m.off)) |
                                     (static_cast<uint64_t>(read32(m.seg, static_cast<uint16_t>(m.off + 4))) << 32);
                        fpu_push(static_cast<double>(static_cast<int64_t>(u)));
                        break;
                    }
                    case 7: { // FISTP m64
                        uint64_t u = static_cast<uint64_t>(fpu_round(fpu_pop()));
                        write32(m.seg, m.off, static_cast<uint32_t>(u & 0xFFFFFFFFu));
                        write32(m.seg, static_cast<uint16_t>(m.off + 4), static_cast<uint32_t>(u >> 32));
                        break;
                    }
                    default: break;
                }
            } else if (m.reg == 4 && m.rm == 0) { // FNSTSW AX
                set_r16(0, static_cast<uint16_t>((fpu_sw_ & ~0x3800u) | ((fpu_top_ & 7) << 11)));
            }
            return true;
        }
    }
    return true;
}

bool Win16Vm::step() {
    bool op32 = false;
    bool addr32 = false;
    int seg_override = -1;
    int rep = 0; // 1 = REPZ/REP, 2 = REPNZ

    uint8_t op = 0;
    for (;;) {
        op = fetch8();
        switch (op) {
            case 0x26: seg_override = 0; continue; // ES:
            case 0x2E: seg_override = 1; continue; // CS:
            case 0x36: seg_override = 2; continue; // SS:
            case 0x3E: seg_override = 3; continue; // DS:
            case 0x64: seg_override = 4; continue; // FS:
            case 0x65: seg_override = 5; continue; // GS:
            case 0x66: op32 = !op32; continue;
            case 0x67: addr32 = !addr32; continue;
            case 0xF0: continue; // LOCK
            case 0xF2: rep = 2; continue; // REPNE
            case 0xF3: rep = 1; continue; // REP/REPE
            default: break;
        }
        break;
    }

    // ALU group (0x00..0x3D)
    if (op < 0x40 && (op & 7) < 6) {
        int alu_op = (op >> 3) & 7;
        int mode = op & 7;
        switch (mode) {
            case 0: { auto m = decode_modrm(addr32, seg_override); wr_rm8(m, alu8(alu_op, rd_rm8(m), get_r8(m.reg))); return true; }
            case 1: {
                auto m = decode_modrm(addr32, seg_override);
                if (!op32) wr_rm16(m, alu16(alu_op, rd_rm16(m), get_r16(m.reg)));
                else wr_rm32(m, alu32(alu_op, rd_rm32(m), get_r32(m.reg)));
                return true;
            }
            case 2: { auto m = decode_modrm(addr32, seg_override); set_r8(m.reg, alu8(alu_op, get_r8(m.reg), rd_rm8(m))); return true; }
            case 3: {
                auto m = decode_modrm(addr32, seg_override);
                if (!op32) set_r16(m.reg, alu16(alu_op, get_r16(m.reg), rd_rm16(m)));
                else set_r32(m.reg, alu32(alu_op, get_r32(m.reg), rd_rm32(m)));
                return true;
            }
            case 4: { set_r8(0, alu8(alu_op, get_r8(0), fetch8())); return true; }
            case 5: {
                if (!op32) set_r16(0, alu16(alu_op, get_r16(0), fetch16()));
                else set_r32(0, alu32(alu_op, get_r32(0), fetch32()));
                return true;
            }
        }
    }

    // INC / DEC / PUSH / POP r16/32 (0x40..0x5F)
    if (op >= 0x40 && op <= 0x47) {
        int r = op & 7;
        bool saved_cf = get_flag(kCF);
        if (!op32) set_r16(r, alu16(0, get_r16(r), 1)); else set_r32(r, alu32(0, get_r32(r), 1));
        set_flag(kCF, saved_cf);
        return true;
    }
    if (op >= 0x48 && op <= 0x4F) {
        int r = op & 7;
        bool saved_cf = get_flag(kCF);
        if (!op32) set_r16(r, alu16(5, get_r16(r), 1)); else set_r32(r, alu32(5, get_r32(r), 1));
        set_flag(kCF, saved_cf);
        return true;
    }
    if (op >= 0x50 && op <= 0x57) {
        int r = op & 7;
        if (!op32) push16(get_r16(r)); else push32(get_r32(r));
        return true;
    }
    if (op >= 0x58 && op <= 0x5F) {
        int r = op & 7;
        if (!op32) set_r16(r, pop16()); else set_r32(r, pop32());
        return true;
    }

    // Jcc rel8 (0x70..0x7F)
    if (op >= 0x70 && op <= 0x7F) {
        int8_t rel = static_cast<int8_t>(fetch8());
        if (eval_cc(op & 0x0F)) ip_ = static_cast<uint16_t>(ip_ + rel);
        return true;
    }

    // XCHG AX, r16 (0x90..0x97)
    if (op >= 0x90 && op <= 0x97) {
        int r = op & 7;
        if (r != 0) {
            if (!op32) { uint16_t t = get_r16(0); set_r16(0, get_r16(r)); set_r16(r, t); }
            else { uint32_t t = get_r32(0); set_r32(0, get_r32(r)); set_r32(r, t); }
        }
        return true;
    }

    // MOV r8, imm8 (0xB0..0xB7) & MOV r16/32, imm (0xB8..0xBF)
    if (op >= 0xB0 && op <= 0xB7) { set_r8(op & 7, fetch8()); return true; }
    if (op >= 0xB8 && op <= 0xBF) {
        if (!op32) set_r16(op & 7, fetch16()); else set_r32(op & 7, fetch32());
        return true;
    }

    // x87 FPU (0xD8..0xDF)
    if (op >= 0xD8 && op <= 0xDF) {
        return exec_fpu(op, addr32, seg_override);
    }

    switch (op) {
        case 0x06: push16(es_); return true;
        case 0x07: es_ = pop16(); return true;
        case 0x0E: push16(cs_); return true;
        case 0x0F: return exec_0f(op32, addr32, seg_override);
        case 0x16: push16(ss_); return true;
        case 0x17: ss_ = pop16(); return true;
        case 0x1E: push16(ds_); return true;
        case 0x1F: ds_ = pop16(); return true;

        case 0x60: { // PUSHA
            uint16_t sp = get_r16(4);
            push16(get_r16(0)); push16(get_r16(1)); push16(get_r16(2)); push16(get_r16(3));
            push16(sp); push16(get_r16(5)); push16(get_r16(6)); push16(get_r16(7));
            return true;
        }
        case 0x61: { // POPA
            set_r16(7, pop16()); set_r16(6, pop16()); set_r16(5, pop16()); (void)pop16();
            set_r16(3, pop16()); set_r16(2, pop16()); set_r16(1, pop16()); set_r16(0, pop16());
            return true;
        }
        case 0x68: // PUSH imm16/32
            if (!op32) push16(fetch16()); else push32(fetch32());
            return true;
        case 0x6A: // PUSH imm8 (sign-extended)
            if (!op32) push16(static_cast<uint16_t>(static_cast<int16_t>(static_cast<int8_t>(fetch8()))));
            else push32(static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(fetch8()))));
            return true;
        case 0x69: case 0x6B: { // IMUL r, r/m, imm
            auto m = decode_modrm(addr32, seg_override);
            if (!op32) {
                int16_t imm = (op == 0x6B) ? static_cast<int16_t>(static_cast<int8_t>(fetch8())) : static_cast<int16_t>(fetch16());
                int32_t prod = static_cast<int32_t>(static_cast<int16_t>(rd_rm16(m))) * imm;
                set_r16(m.reg, static_cast<uint16_t>(prod));
                bool ov = (prod != static_cast<int16_t>(prod));
                set_flag(kCF, ov); set_flag(kOF, ov);
            } else {
                int32_t imm = (op == 0x6B) ? static_cast<int32_t>(static_cast<int8_t>(fetch8())) : static_cast<int32_t>(fetch32());
                int64_t prod = static_cast<int64_t>(static_cast<int32_t>(rd_rm32(m))) * imm;
                set_r32(m.reg, static_cast<uint32_t>(prod));
                bool ov = (prod != static_cast<int32_t>(prod));
                set_flag(kCF, ov); set_flag(kOF, ov);
            }
            return true;
        }

        // Immediate ALU group 0x80..0x83
        case 0x80: case 0x82: {
            auto m = decode_modrm(addr32, seg_override);
            uint8_t imm = fetch8();
            wr_rm8(m, alu8(m.reg, rd_rm8(m), imm));
            return true;
        }
        case 0x81: {
            auto m = decode_modrm(addr32, seg_override);
            if (!op32) { uint16_t imm = fetch16(); wr_rm16(m, alu16(m.reg, rd_rm16(m), imm)); }
            else { uint32_t imm = fetch32(); wr_rm32(m, alu32(m.reg, rd_rm32(m), imm)); }
            return true;
        }
        case 0x83: {
            auto m = decode_modrm(addr32, seg_override);
            int8_t simm = static_cast<int8_t>(fetch8());
            if (!op32) wr_rm16(m, alu16(m.reg, rd_rm16(m), static_cast<uint16_t>(static_cast<int16_t>(simm))));
            else wr_rm32(m, alu32(m.reg, rd_rm32(m), static_cast<uint32_t>(static_cast<int32_t>(simm))));
            return true;
        }

        // TEST / XCHG / MOV
        case 0x84: { auto m = decode_modrm(addr32, seg_override); alu8(4, rd_rm8(m), get_r8(m.reg)); return true; }
        case 0x85: {
            auto m = decode_modrm(addr32, seg_override);
            if (!op32) alu16(4, rd_rm16(m), get_r16(m.reg)); else alu32(4, rd_rm32(m), get_r32(m.reg));
            return true;
        }
        case 0x86: { auto m = decode_modrm(addr32, seg_override); uint8_t t = rd_rm8(m); wr_rm8(m, get_r8(m.reg)); set_r8(m.reg, t); return true; }
        case 0x87: {
            auto m = decode_modrm(addr32, seg_override);
            if (!op32) { uint16_t t = rd_rm16(m); wr_rm16(m, get_r16(m.reg)); set_r16(m.reg, t); }
            else { uint32_t t = rd_rm32(m); wr_rm32(m, get_r32(m.reg)); set_r32(m.reg, t); }
            return true;
        }
        case 0x88: { auto m = decode_modrm(addr32, seg_override); wr_rm8(m, get_r8(m.reg)); return true; }
        case 0x89: {
            auto m = decode_modrm(addr32, seg_override);
            if (!op32) wr_rm16(m, get_r16(m.reg)); else wr_rm32(m, get_r32(m.reg));
            return true;
        }
        case 0x8A: { auto m = decode_modrm(addr32, seg_override); set_r8(m.reg, rd_rm8(m)); return true; }
        case 0x8B: {
            auto m = decode_modrm(addr32, seg_override);
            if (!op32) set_r16(m.reg, rd_rm16(m)); else set_r32(m.reg, rd_rm32(m));
            return true;
        }
        case 0x8C: { auto m = decode_modrm(addr32, seg_override); wr_rm16(m, get_sreg(m.reg)); return true; }
        case 0x8D: { // LEA
            auto m = decode_modrm(addr32, seg_override);
            if (!op32) set_r16(m.reg, m.off); else set_r32(m.reg, m.off);
            return true;
        }
        case 0x8E: { auto m = decode_modrm(addr32, seg_override); set_sreg(m.reg, rd_rm16(m)); return true; }
        case 0x8F: { auto m = decode_modrm(addr32, seg_override); wr_rm16(m, pop16()); return true; }

        case 0x98: // CBW / CWDE
            if (!op32) set_r16(0, static_cast<uint16_t>(static_cast<int16_t>(static_cast<int8_t>(get_r8(0)))));
            else set_r32(0, static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(get_r16(0)))));
            return true;
        case 0x99: // CWD / CDQ
            if (!op32) set_r16(2, (get_r16(0) & 0x8000) ? 0xFFFF : 0x0000);
            else set_r32(2, (get_r32(0) & 0x80000000u) ? 0xFFFFFFFFu : 0x00000000u);
            return true;
        case 0x9A: { // CALL FAR ptr16:16
            uint16_t new_ip = fetch16();
            uint16_t new_cs = fetch16();
            push16(cs_);
            push16(ip_);
            cs_ = new_cs;
            ip_ = new_ip;
            return true;
        }
        case 0x9B: return true; // WAIT
        case 0x9C: push16(flags_); return true;
        case 0x9D: flags_ = (pop16() & 0x0FD5u) | 0x0202u; return true;
        case 0x9E: flags_ = (flags_ & 0xFF00u) | (get_r8(4) & 0xD5u) | 0x02u; return true; // SAHF
        case 0x9F: set_r8(4, static_cast<uint8_t>(flags_ & 0xFF)); return true; // LAHF

        // Direct moffs MOVs
        case 0xA0: { uint16_t off = fetch16(); set_r8(0, read8(effective_seg(seg_override, ds_), off)); return true; }
        case 0xA1: {
            uint16_t off = fetch16();
            uint16_t seg = effective_seg(seg_override, ds_);
            if (!op32) set_r16(0, read16(seg, off)); else set_r32(0, read32(seg, off));
            return true;
        }
        case 0xA2: { uint16_t off = fetch16(); write8(effective_seg(seg_override, ds_), off, get_r8(0)); return true; }
        case 0xA3: {
            uint16_t off = fetch16();
            uint16_t seg = effective_seg(seg_override, ds_);
            if (!op32) write16(seg, off, get_r16(0)); else write32(seg, off, get_r32(0));
            return true;
        }

        // String instructions (MOVS, CMPS, STOS, LODS, SCAS)
        case 0xA4: case 0xA5: { // MOVSB / MOVSW / MOVSD
            int step_sz = (op == 0xA4) ? 1 : (op32 ? 4 : 2);
            int delta = get_flag(kDF) ? -step_sz : step_sz;
            uint16_t sseg = effective_seg(seg_override, ds_);
            uint16_t cnt = rep ? get_r16(1) : 1;
            uint16_t si = get_r16(6), di = get_r16(7);
            while (cnt--) {
                if (step_sz == 1) write8(es_, di, read8(sseg, si));
                else if (step_sz == 2) write16(es_, di, read16(sseg, si));
                else write32(es_, di, read32(sseg, si));
                si = static_cast<uint16_t>(si + delta);
                di = static_cast<uint16_t>(di + delta);
            }
            set_r16(6, si); set_r16(7, di);
            if (rep) set_r16(1, 0);
            return true;
        }
        case 0xA6: case 0xA7: { // CMPSB / CMPSW
            int step_sz = (op == 0xA6) ? 1 : (op32 ? 4 : 2);
            int delta = get_flag(kDF) ? -step_sz : step_sz;
            uint16_t sseg = effective_seg(seg_override, ds_);
            uint16_t cnt = rep ? get_r16(1) : 1;
            uint16_t si = get_r16(6), di = get_r16(7);
            while (cnt) {
                if (step_sz == 1) alu8(7, read8(sseg, si), read8(es_, di));
                else if (step_sz == 2) alu16(7, read16(sseg, si), read16(es_, di));
                else alu32(7, read32(sseg, si), read32(es_, di));
                si = static_cast<uint16_t>(si + delta);
                di = static_cast<uint16_t>(di + delta);
                --cnt;
                if (rep == 1 && !get_flag(kZF)) break;
                if (rep == 2 && get_flag(kZF)) break;
            }
            set_r16(6, si); set_r16(7, di);
            if (rep) set_r16(1, cnt);
            return true;
        }
        case 0xA8: alu8(4, get_r8(0), fetch8()); return true;
        case 0xA9:
            if (!op32) alu16(4, get_r16(0), fetch16()); else alu32(4, get_r32(0), fetch32());
            return true;
        case 0xAA: case 0xAB: { // STOSB / STOSW / STOSD
            int step_sz = (op == 0xAA) ? 1 : (op32 ? 4 : 2);
            int delta = get_flag(kDF) ? -step_sz : step_sz;
            uint16_t cnt = rep ? get_r16(1) : 1;
            uint16_t di = get_r16(7);
            while (cnt--) {
                if (step_sz == 1) write8(es_, di, get_r8(0));
                else if (step_sz == 2) write16(es_, di, get_r16(0));
                else write32(es_, di, get_r32(0));
                di = static_cast<uint16_t>(di + delta);
            }
            set_r16(7, di);
            if (rep) set_r16(1, 0);
            return true;
        }
        case 0xAC: case 0xAD: { // LODSB / LODSW / LODSD
            int step_sz = (op == 0xAC) ? 1 : (op32 ? 4 : 2);
            int delta = get_flag(kDF) ? -step_sz : step_sz;
            uint16_t sseg = effective_seg(seg_override, ds_);
            uint16_t cnt = rep ? get_r16(1) : 1;
            uint16_t si = get_r16(6);
            while (cnt--) {
                if (step_sz == 1) set_r8(0, read8(sseg, si));
                else if (step_sz == 2) set_r16(0, read16(sseg, si));
                else set_r32(0, read32(sseg, si));
                si = static_cast<uint16_t>(si + delta);
            }
            set_r16(6, si);
            if (rep) set_r16(1, 0);
            return true;
        }
        case 0xAE: case 0xAF: { // SCASB / SCASW
            int step_sz = (op == 0xAE) ? 1 : (op32 ? 4 : 2);
            int delta = get_flag(kDF) ? -step_sz : step_sz;
            uint16_t cnt = rep ? get_r16(1) : 1;
            uint16_t di = get_r16(7);
            while (cnt) {
                if (step_sz == 1) alu8(7, get_r8(0), read8(es_, di));
                else if (step_sz == 2) alu16(7, get_r16(0), read16(es_, di));
                else alu32(7, get_r32(0), read32(es_, di));
                di = static_cast<uint16_t>(di + delta);
                --cnt;
                if (rep == 1 && !get_flag(kZF)) break;
                if (rep == 2 && get_flag(kZF)) break;
            }
            set_r16(7, di);
            if (rep) set_r16(1, cnt);
            return true;
        }

        // Shifts / Rotates (0xC0, 0xC1, 0xD0, 0xD1, 0xD2, 0xD3)
        case 0xC0: case 0xD0: case 0xD2: {
            auto m = decode_modrm(addr32, seg_override);
            uint8_t cnt = (op == 0xC0) ? fetch8() : ((op == 0xD0) ? 1 : get_r8(1));
            cnt &= 31;
            if (cnt) {
                uint8_t v = rd_rm8(m);
                uint8_t orig = v;
                switch (m.reg) {
                    case 0: { uint8_t c = cnt & 7; if (c) v = static_cast<uint8_t>((v << c) | (v >> (8 - c))); set_flag(kCF, (v & 1) != 0); if (cnt == 1) set_flag(kOF, ((v >> 7) ^ (v & 1)) != 0); break; }
                    case 1: { uint8_t c = cnt & 7; if (c) v = static_cast<uint8_t>((v >> c) | (v << (8 - c))); set_flag(kCF, (v & 0x80) != 0); if (cnt == 1) set_flag(kOF, (((v >> 7) ^ (v >> 6)) & 1) != 0); break; }
                    case 2: { for (int i = 0; i < cnt; ++i) { bool c = get_flag(kCF); set_flag(kCF, (v & 0x80) != 0); v = static_cast<uint8_t>((v << 1) | (c ? 1 : 0)); } break; }
                    case 3: { for (int i = 0; i < cnt; ++i) { bool c = get_flag(kCF); set_flag(kCF, (v & 1) != 0); v = static_cast<uint8_t>((v >> 1) | (c ? 0x80 : 0)); } break; }
                    case 4: case 6: {
                        set_flag(kCF, cnt <= 8 && ((orig >> (8 - cnt)) & 1) != 0);
                        v = (cnt >= 8) ? 0 : static_cast<uint8_t>(v << cnt);
                        if (cnt == 1) set_flag(kOF, ((v >> 7) ^ (get_flag(kCF) ? 1 : 0)) != 0);
                        update_zsp8(v);
                        break;
                    }
                    case 5: {
                        set_flag(kCF, cnt <= 8 && ((orig >> (cnt - 1)) & 1) != 0);
                        v = (cnt >= 8) ? 0 : static_cast<uint8_t>(v >> cnt);
                        if (cnt == 1) set_flag(kOF, (orig & 0x80) != 0);
                        update_zsp8(v);
                        break;
                    }
                    case 7: {
                        int8_t sv = static_cast<int8_t>(orig);
                        set_flag(kCF, ((sv >> std::min<int>(cnt - 1, 7)) & 1) != 0);
                        v = static_cast<uint8_t>(cnt >= 8 ? (sv < 0 ? -1 : 0) : (sv >> cnt));
                        if (cnt == 1) set_flag(kOF, false);
                        update_zsp8(v);
                        break;
                    }
                }
                wr_rm8(m, v);
            }
            return true;
        }
        case 0xC1: case 0xD1: case 0xD3: {
            auto m = decode_modrm(addr32, seg_override);
            uint8_t cnt = (op == 0xC1) ? fetch8() : ((op == 0xD1) ? 1 : get_r8(1));
            cnt &= 31;
            if (cnt) {
                if (!op32) {
                    uint16_t v = rd_rm16(m);
                    uint16_t orig = v;
                    switch (m.reg) {
                        case 0: { uint8_t c = cnt & 15; if (c) v = static_cast<uint16_t>((v << c) | (v >> (16 - c))); set_flag(kCF, (v & 1) != 0); if (cnt == 1) set_flag(kOF, ((v >> 15) ^ (v & 1)) != 0); break; }
                        case 1: { uint8_t c = cnt & 15; if (c) v = static_cast<uint16_t>((v >> c) | (v << (16 - c))); set_flag(kCF, (v & 0x8000) != 0); if (cnt == 1) set_flag(kOF, (((v >> 15) ^ (v >> 14)) & 1) != 0); break; }
                        case 2: { for (int i = 0; i < cnt; ++i) { bool c = get_flag(kCF); set_flag(kCF, (v & 0x8000) != 0); v = static_cast<uint16_t>((v << 1) | (c ? 1 : 0)); } break; }
                        case 3: { for (int i = 0; i < cnt; ++i) { bool c = get_flag(kCF); set_flag(kCF, (v & 1) != 0); v = static_cast<uint16_t>((v >> 1) | (c ? 0x8000 : 0)); } break; }
                        case 4: case 6: {
                            set_flag(kCF, cnt <= 16 && ((orig >> (16 - cnt)) & 1) != 0);
                            v = (cnt >= 16) ? 0 : static_cast<uint16_t>(v << cnt);
                            if (cnt == 1) set_flag(kOF, ((v >> 15) ^ (get_flag(kCF) ? 1 : 0)) != 0);
                            update_zsp16(v);
                            break;
                        }
                        case 5: {
                            set_flag(kCF, cnt <= 16 && ((orig >> (cnt - 1)) & 1) != 0);
                            v = (cnt >= 16) ? 0 : static_cast<uint16_t>(v >> cnt);
                            if (cnt == 1) set_flag(kOF, (orig & 0x8000) != 0);
                            update_zsp16(v);
                            break;
                        }
                        case 7: {
                            int16_t sv = static_cast<int16_t>(orig);
                            set_flag(kCF, ((sv >> std::min<int>(cnt - 1, 15)) & 1) != 0);
                            v = static_cast<uint16_t>(cnt >= 16 ? (sv < 0 ? -1 : 0) : (sv >> cnt));
                            if (cnt == 1) set_flag(kOF, false);
                            update_zsp16(v);
                            break;
                        }
                    }
                    wr_rm16(m, v);
                } else {
                    uint32_t v = rd_rm32(m);
                    uint32_t orig = v;
                    switch (m.reg) {
                        case 0: v = (v << cnt) | (v >> (32 - cnt)); set_flag(kCF, (v & 1) != 0); break;
                        case 1: v = (v >> cnt) | (v << (32 - cnt)); set_flag(kCF, (v & 0x80000000u) != 0); break;
                        case 2: { for (int i = 0; i < cnt; ++i) { bool c = get_flag(kCF); set_flag(kCF, (v & 0x80000000u) != 0); v = (v << 1) | (c ? 1u : 0u); } break; }
                        case 3: { for (int i = 0; i < cnt; ++i) { bool c = get_flag(kCF); set_flag(kCF, (v & 1) != 0); v = (v >> 1) | (c ? 0x80000000u : 0u); } break; }
                        case 4: case 6: set_flag(kCF, ((orig >> (32 - cnt)) & 1) != 0); v <<= cnt; update_zsp32(v); break;
                        case 5: set_flag(kCF, ((orig >> (cnt - 1)) & 1) != 0); v >>= cnt; update_zsp32(v); break;
                        case 7: { int32_t sv = static_cast<int32_t>(orig); set_flag(kCF, ((sv >> (cnt - 1)) & 1) != 0); v = static_cast<uint32_t>(sv >> cnt); update_zsp32(v); break; }
                    }
                    wr_rm32(m, v);
                }
            }
            return true;
        }

        // RET / RETF / LES / LDS / ENTER / LEAVE
        case 0xC2: { uint16_t n = fetch16(); ip_ = pop16(); set_r16(4, static_cast<uint16_t>(get_r16(4) + n)); return true; }
        case 0xC3: { ip_ = pop16(); return true; }
        case 0xC4: { // LES
            auto m = decode_modrm(addr32, seg_override);
            set_r16(m.reg, read16(m.seg, m.off));
            es_ = read16(m.seg, static_cast<uint16_t>(m.off + 2));
            return true;
        }
        case 0xC5: { // LDS
            auto m = decode_modrm(addr32, seg_override);
            set_r16(m.reg, read16(m.seg, m.off));
            ds_ = read16(m.seg, static_cast<uint16_t>(m.off + 2));
            return true;
        }
        case 0xC6: { auto m = decode_modrm(addr32, seg_override); wr_rm8(m, fetch8()); return true; }
        case 0xC7: {
            auto m = decode_modrm(addr32, seg_override);
            if (!op32) wr_rm16(m, fetch16()); else wr_rm32(m, fetch32());
            return true;
        }
        case 0xC8: { // ENTER imm16, imm8
            uint16_t alloc = fetch16();
            uint8_t nest = fetch8() & 31;
            push16(get_r16(5));
            uint16_t frame = get_r16(4);
            if (nest > 0) {
                for (int i = 1; i < nest; ++i) {
                    set_r16(5, static_cast<uint16_t>(get_r16(5) - 2));
                    push16(read16(ss_, get_r16(5)));
                }
                push16(frame);
            }
            set_r16(5, frame);
            set_r16(4, static_cast<uint16_t>(get_r16(4) - alloc));
            return true;
        }
        case 0xC9: { // LEAVE
            set_r16(4, get_r16(5));
            set_r16(5, pop16());
            return true;
        }
        case 0xCA: { uint16_t n = fetch16(); ip_ = pop16(); cs_ = pop16(); set_r16(4, static_cast<uint16_t>(get_r16(4) + n)); return true; }
        case 0xCB: { ip_ = pop16(); cs_ = pop16(); return true; }
        case 0xCD: { // INT imm8
            uint8_t num = fetch8();
            if (num == 0x21) return handle_dos_int21();
            return true;
        }

        // LOOP / JCXZ / CALL / JMP
        case 0xE0: { int8_t r = static_cast<int8_t>(fetch8()); uint16_t cx = static_cast<uint16_t>(get_r16(1) - 1); set_r16(1, cx); if (cx && !get_flag(kZF)) ip_ = static_cast<uint16_t>(ip_ + r); return true; }
        case 0xE1: { int8_t r = static_cast<int8_t>(fetch8()); uint16_t cx = static_cast<uint16_t>(get_r16(1) - 1); set_r16(1, cx); if (cx && get_flag(kZF)) ip_ = static_cast<uint16_t>(ip_ + r); return true; }
        case 0xE2: { int8_t r = static_cast<int8_t>(fetch8()); uint16_t cx = static_cast<uint16_t>(get_r16(1) - 1); set_r16(1, cx); if (cx) ip_ = static_cast<uint16_t>(ip_ + r); return true; }
        case 0xE3: { int8_t r = static_cast<int8_t>(fetch8()); if (get_r16(1) == 0) ip_ = static_cast<uint16_t>(ip_ + r); return true; }
        case 0xE8: { int16_t rel = static_cast<int16_t>(fetch16()); push16(ip_); ip_ = static_cast<uint16_t>(ip_ + rel); return true; }
        case 0xE9: { int16_t rel = static_cast<int16_t>(fetch16()); ip_ = static_cast<uint16_t>(ip_ + rel); return true; }
        case 0xEA: { uint16_t nip = fetch16(); uint16_t ncs = fetch16(); cs_ = ncs; ip_ = nip; return true; }
        case 0xEB: { int8_t rel = static_cast<int8_t>(fetch8()); ip_ = static_cast<uint16_t>(ip_ + rel); return true; }

        // Flag ops
        case 0xF5: set_flag(kCF, !get_flag(kCF)); return true;
        case 0xF8: set_flag(kCF, false); return true;
        case 0xF9: set_flag(kCF, true); return true;
        case 0xFA: return true; // CLI
        case 0xFB: return true; // STI
        case 0xFC: set_flag(kDF, false); return true;
        case 0xFD: set_flag(kDF, true); return true;

        // Unary Group 3 (0xF6 / 0xF7): TEST, NOT, NEG, MUL, IMUL, DIV, IDIV
        case 0xF6: {
            auto m = decode_modrm(addr32, seg_override);
            uint8_t v = rd_rm8(m);
            switch (m.reg) {
                case 0: case 1: alu8(4, v, fetch8()); break;
                case 2: wr_rm8(m, static_cast<uint8_t>(~v)); break;
                case 3: wr_rm8(m, alu8(5, 0, v)); set_flag(kCF, v != 0); break;
                case 4: { uint16_t p = static_cast<uint16_t>(get_r8(0)) * v; set_r16(0, p); set_flag(kCF, (p >> 8) != 0); set_flag(kOF, (p >> 8) != 0); break; }
                case 5: { int16_t p = static_cast<int16_t>(static_cast<int8_t>(get_r8(0))) * static_cast<int8_t>(v); set_r16(0, static_cast<uint16_t>(p)); bool ov = (p != static_cast<int8_t>(p)); set_flag(kCF, ov); set_flag(kOF, ov); break; }
                case 6: { if (v == 0) { last_error_ = "DIV8 by zero"; return false; } uint16_t num = get_r16(0); set_r8(0, static_cast<uint8_t>(num / v)); set_r8(4, static_cast<uint8_t>(num % v)); break; }
                case 7: { int8_t sv = static_cast<int8_t>(v); if (sv == 0) { last_error_ = "IDIV8 by zero"; return false; } int16_t num = static_cast<int16_t>(get_r16(0)); set_r8(0, static_cast<uint8_t>(num / sv)); set_r8(4, static_cast<uint8_t>(num % sv)); break; }
            }
            return true;
        }
        case 0xF7: {
            auto m = decode_modrm(addr32, seg_override);
            if (!op32) {
                uint16_t v = rd_rm16(m);
                switch (m.reg) {
                    case 0: case 1: alu16(4, v, fetch16()); break;
                    case 2: wr_rm16(m, static_cast<uint16_t>(~v)); break;
                    case 3: wr_rm16(m, alu16(5, 0, v)); set_flag(kCF, v != 0); break;
                    case 4: { uint32_t p = static_cast<uint32_t>(get_r16(0)) * v; set_r16(0, static_cast<uint16_t>(p)); set_r16(2, static_cast<uint16_t>(p >> 16)); bool ov = (p >> 16) != 0; set_flag(kCF, ov); set_flag(kOF, ov); break; }
                    case 5: { int32_t p = static_cast<int32_t>(static_cast<int16_t>(get_r16(0))) * static_cast<int16_t>(v); set_r16(0, static_cast<uint16_t>(p)); set_r16(2, static_cast<uint16_t>(p >> 16)); bool ov = (p != static_cast<int16_t>(p)); set_flag(kCF, ov); set_flag(kOF, ov); break; }
                    case 6: { if (v == 0) { last_error_ = "DIV16 by zero"; return false; } uint32_t num = (static_cast<uint32_t>(get_r16(2)) << 16) | get_r16(0); set_r16(0, static_cast<uint16_t>(num / v)); set_r16(2, static_cast<uint16_t>(num % v)); break; }
                    case 7: { int16_t sv = static_cast<int16_t>(v); if (sv == 0) { last_error_ = "IDIV16 by zero"; return false; } int32_t num = static_cast<int32_t>((static_cast<uint32_t>(get_r16(2)) << 16) | get_r16(0)); set_r16(0, static_cast<uint16_t>(num / sv)); set_r16(2, static_cast<uint16_t>(num % sv)); break; }
                }
            } else {
                uint32_t v = rd_rm32(m);
                switch (m.reg) {
                    case 0: case 1: alu32(4, v, fetch32()); break;
                    case 2: wr_rm32(m, ~v); break;
                    case 3: wr_rm32(m, alu32(5, 0, v)); set_flag(kCF, v != 0); break;
                    case 4: { uint64_t p = static_cast<uint64_t>(get_r32(0)) * v; set_r32(0, static_cast<uint32_t>(p)); set_r32(2, static_cast<uint32_t>(p >> 32)); bool ov = (p >> 32) != 0; set_flag(kCF, ov); set_flag(kOF, ov); break; }
                    case 5: { int64_t p = static_cast<int64_t>(static_cast<int32_t>(get_r32(0))) * static_cast<int32_t>(v); set_r32(0, static_cast<uint32_t>(p)); set_r32(2, static_cast<uint32_t>(p >> 32)); bool ov = (p != static_cast<int32_t>(p)); set_flag(kCF, ov); set_flag(kOF, ov); break; }
                    case 6: { if (v == 0) { last_error_ = "DIV32 by zero"; return false; } uint64_t num = (static_cast<uint64_t>(get_r32(2)) << 32) | get_r32(0); set_r32(0, static_cast<uint32_t>(num / v)); set_r32(2, static_cast<uint32_t>(num % v)); break; }
                    case 7: { int32_t sv = static_cast<int32_t>(v); if (sv == 0) { last_error_ = "IDIV32 by zero"; return false; } int64_t num = static_cast<int64_t>((static_cast<uint64_t>(get_r32(2)) << 32) | get_r32(0)); set_r32(0, static_cast<uint32_t>(num / sv)); set_r32(2, static_cast<uint32_t>(num % sv)); break; }
                }
            }
            return true;
        }

        // Group 4 / 5 (0xFE / 0xFF)
        case 0xFE: {
            auto m = decode_modrm(addr32, seg_override);
            bool saved_cf = get_flag(kCF);
            if (m.reg == 0) wr_rm8(m, alu8(0, rd_rm8(m), 1));
            else if (m.reg == 1) wr_rm8(m, alu8(5, rd_rm8(m), 1));
            set_flag(kCF, saved_cf);
            return true;
        }
        case 0xFF: {
            auto m = decode_modrm(addr32, seg_override);
            switch (m.reg) {
                case 0: { bool cf = get_flag(kCF); if (!op32) wr_rm16(m, alu16(0, rd_rm16(m), 1)); else wr_rm32(m, alu32(0, rd_rm32(m), 1)); set_flag(kCF, cf); break; }
                case 1: { bool cf = get_flag(kCF); if (!op32) wr_rm16(m, alu16(5, rd_rm16(m), 1)); else wr_rm32(m, alu32(5, rd_rm32(m), 1)); set_flag(kCF, cf); break; }
                case 2: { uint16_t tgt = rd_rm16(m); push16(ip_); ip_ = tgt; break; }
                case 3: { // CALL FAR m16:16
                    uint16_t nip = read16(m.seg, m.off);
                    uint16_t ncs = read16(m.seg, static_cast<uint16_t>(m.off + 2));
                    push16(cs_); push16(ip_);
                    cs_ = ncs; ip_ = nip;
                    break;
                }
                case 4: ip_ = rd_rm16(m); break;
                case 5: { // JMP FAR m16:16
                    uint16_t nip = read16(m.seg, m.off);
                    uint16_t ncs = read16(m.seg, static_cast<uint16_t>(m.off + 2));
                    cs_ = ncs; ip_ = nip;
                    break;
                }
                case 6: if (!op32) push16(rd_rm16(m)); else push32(rd_rm32(m)); break;
                default:
                    last_error_ = "Invalid FF /7";
                    return false;
            }
            return true;
        }

        default: {
            char msg[128];
            std::snprintf(msg, sizeof(msg), "Unimplemented x86-16 opcode 0x%02X at %04X:%04X", op, cs_, static_cast<uint16_t>(ip_ - 1));
            last_error_ = msg;
            return false;
        }
    }
}

} // namespace encarta
