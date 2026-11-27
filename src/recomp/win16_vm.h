#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace encarta {

// Self-contained Win16 NE Protected-Mode x86-16 + x87 Execution Engine.
// Loads Win16 DLLs (such as POEMWINC.DLL) directly from disk01.iso at runtime,
// resolving NE relocations, LDT huge-pointer selectors (__AHSHIFT/__AHINCR),
// and Win16 KERNEL/GDI/USER/win87em APIs with zero copyrighted binary code in the repo.
class Win16Vm {
public:
    Win16Vm();
    ~Win16Vm() = default;

    // Loads a Win16 NE DLL from memory and runs its LibMain entry point.
    bool load_ne_dll(const uint8_t* data, size_t size);
    bool is_loaded() const { return loaded_; }

    // Look up an exported symbol by ordinal or name (case-insensitive).
    bool get_export(uint16_t ordinal, uint16_t& out_seg, uint16_t& out_off) const;
    bool get_export(const std::string& name, uint16_t& out_seg, uint16_t& out_off) const;

    // Win16 Global memory management (accessible by host callers such as PoemFifDecoder).
    uint16_t global_alloc(uint16_t flags, uint32_t size);
    uint16_t global_realloc(uint16_t hmem, uint32_t new_size, uint16_t flags);
    uint16_t global_free(uint16_t hmem);
    uint32_t global_size(uint16_t hmem) const;
    uint8_t* global_ptr(uint16_t hmem);
    const uint8_t* global_ptr(uint16_t hmem) const;

    // Direct memory access via Win16 seg:off.
    uint8_t* resolve_ptr(uint16_t seg, uint16_t off, size_t min_bytes = 1);
    const uint8_t* resolve_ptr(uint16_t seg, uint16_t off, size_t min_bytes = 1) const;
    uint8_t read8(uint16_t seg, uint16_t off) const;
    uint16_t read16(uint16_t seg, uint16_t off) const;
    uint32_t read32(uint16_t seg, uint16_t off) const;
    void write8(uint16_t seg, uint16_t off, uint8_t v);
    void write16(uint16_t seg, uint16_t off, uint16_t v);
    void write32(uint16_t seg, uint16_t off, uint32_t v);

    // Invokes a far Win16 function. Caller supplies the 16-bit words to push onto the stack
    // in push order (for Pascal convention, left-to-right; callee cleans stack via RETF N).
    // Returns DX:AX combined as (DX << 16) | AX.
    bool call_far(uint16_t seg, uint16_t off, const std::vector<uint16_t>& push_words, uint32_t& out_dx_ax);

    // Access stack/scratch memory for host-side pointer arguments (e.g. &hOut).
    uint16_t stack_seg() const { return ss_; }
    uint16_t dgroup_seg() const { return dgroup_sel_; }
    const std::string& last_error() const { return last_error_; }

    // Mount an in-memory read-only virtual file accessible to Win16 _lopen/_lread/_llseek/INT 21h.
    void mount_virtual_file(const std::string& name, std::vector<uint8_t> data);
    std::string read_cstr(uint16_t seg, uint16_t off, size_t max_len = 512) const;
    void write_cstr(uint16_t seg, uint16_t off, const std::string& s);

private:
    static constexpr uint16_t kAhShift = 3;
    static constexpr uint16_t kAhIncr  = 8;
    static constexpr uint16_t kThunkSeg = 0xFFE8;
    static constexpr uint16_t kRetSeg   = 0xFFF0;

    struct MemoryBlock {
        uint32_t id = 0;
        std::vector<uint8_t> data;
        uint16_t base_sel = 0;
        uint16_t num_sels = 0;
        uint32_t flat_base = 0;
        bool alive = false;
    };

    struct SelectorDesc {
        uint32_t block_id = 0;
        uint32_t block_offset = 0;
        uint32_t limit = 0;
        uint32_t flat_base = 0;
        bool valid = false;
    };

    struct ThunkEntry {
        std::string module;
        uint16_t ordinal = 0;
        std::string name;
    };

    // Selector/Memory helpers
    uint16_t alloc_contiguous_selectors(uint16_t count);
    void free_selectors(uint16_t base_sel, uint16_t count);
    uint16_t register_block(std::vector<uint8_t>&& data, uint32_t min_size = 0);
    MemoryBlock* find_block_by_sel(uint16_t sel);
    const MemoryBlock* find_block_by_sel(uint16_t sel) const;

    // Local heap (inside DGROUP DS)
    void local_init(uint16_t seg, uint16_t start, uint16_t end);
    uint16_t local_alloc(uint16_t flags, uint16_t bytes);
    uint16_t local_realloc(uint16_t hmem, uint16_t bytes, uint16_t flags);
    uint16_t local_free(uint16_t hmem);
    uint16_t local_size(uint16_t hmem) const;

    // Thunk dispatch
    uint16_t register_thunk(const std::string& mod, uint16_t ord, const std::string& name);
    bool dispatch_thunk(uint16_t ip);
    bool handle_dos_int21();

    // CPU execution
    bool run_until_return(uint64_t max_steps = 80'000'000);
    bool step();
    bool exec_0f(bool op32, bool addr32, int seg_override);
    bool exec_fpu(uint8_t esc, bool addr32, int seg_override);

    // ModRM / EA decoding
    struct ModRm {
        uint8_t mod, reg, rm;
        uint16_t seg;
        uint16_t off;
        bool is_mem;
    };
    ModRm decode_modrm(bool addr32, int seg_override);
    uint16_t effective_seg(int seg_override, uint16_t default_seg) const;

    uint8_t fetch8();
    uint16_t fetch16();
    uint32_t fetch32();

    uint8_t get_r8(int r) const;
    void set_r8(int r, uint8_t v);
    uint16_t get_r16(int r) const;
    void set_r16(int r, uint16_t v);
    uint32_t get_r32(int r) const;
    void set_r32(int r, uint32_t v);
    uint16_t get_sreg(int r) const;
    void set_sreg(int r, uint16_t v);

    uint8_t rd_rm8(const ModRm& m) const;
    void wr_rm8(const ModRm& m, uint8_t v);
    uint16_t rd_rm16(const ModRm& m) const;
    void wr_rm16(const ModRm& m, uint16_t v);
    uint32_t rd_rm32(const ModRm& m) const;
    void wr_rm32(const ModRm& m, uint32_t v);

    void push16(uint16_t v);
    uint16_t pop16();
    void push32(uint32_t v);
    uint32_t pop32();

    // ALU & Flags
    enum : uint16_t {
        kCF = 0x0001,
        kPF = 0x0004,
        kAF = 0x0010,
        kZF = 0x0040,
        kSF = 0x0080,
        kDF = 0x0400,
        kOF = 0x0800
    };
    void set_flag(uint16_t mask, bool cond) { if (cond) flags_ |= mask; else flags_ &= ~mask; }
    bool get_flag(uint16_t mask) const { return (flags_ & mask) != 0; }
    void update_zsp8(uint8_t r);
    void update_zsp16(uint16_t r);
    void update_zsp32(uint32_t r);
    uint8_t alu8(int op, uint8_t a, uint8_t b);
    uint16_t alu16(int op, uint16_t a, uint16_t b);
    uint32_t alu32(int op, uint32_t a, uint32_t b);
    bool eval_cc(int cc) const;

    // x87 FPU stack
    void fpu_reset();
    void fpu_push(double v);
    double fpu_pop();
    double& fpu_st(int i) { return fpu_regs_[(fpu_top_ + i) & 7]; }
    double fpu_read_ext80(uint16_t seg, uint16_t off) const;
    void fpu_write_ext80(uint16_t seg, uint16_t off, double v);

    // CPU Registers (8 x 32-bit GPRs: EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI)
    std::array<uint32_t, 8> gpr_{};
    uint16_t es_ = 0, cs_ = 0, ss_ = 0, ds_ = 0, fs_ = 0, gs_ = 0;
    uint16_t ip_ = 0;
    uint16_t flags_ = 0x0202;

    // x87 FPU state
    std::array<double, 8> fpu_regs_{};
    int fpu_top_ = 0;
    uint16_t fpu_sw_ = 0;
    uint16_t fpu_cw_ = 0x037F;

    // Memory & LDT
    std::array<SelectorDesc, 8192> ldt_{};
    std::unordered_map<uint32_t, MemoryBlock> blocks_;
    uint32_t next_block_id_ = 1;
    uint32_t next_flat_addr_ = 0x00100000;

    // Local heap inside DGROUP
    struct LocalChunk {
        uint16_t offset = 0;
        uint16_t size = 0;
        bool used = false;
    };
    uint16_t local_heap_seg_ = 0;
    uint16_t local_heap_next_ = 0;
    uint16_t local_heap_end_ = 0;
    std::vector<LocalChunk> local_chunks_;

    // Loaded NE module metadata
    bool loaded_ = false;
    uint16_t dgroup_sel_ = 0;
    uint16_t stack_sel_ = 0;
    std::vector<uint16_t> seg_selectors_; // 1-based NE segment index -> selector
    std::unordered_map<uint16_t, std::pair<uint16_t, uint16_t>> exports_by_ord_;
    std::unordered_map<std::string, uint16_t> exports_by_name_;
    std::vector<ThunkEntry> thunks_;
    std::unordered_map<std::string, uint16_t> thunk_dedup_;
    uint16_t next_gdi_handle_ = 0x1000;

    // Virtual in-memory file handles for Win16 DLLs (e.g., REDLLWIN.DLL reading REN3O410.DAT / RENTF330.DAT)
    struct VirtualOpenFile {
        std::string key;
        uint64_t pos = 0;
        bool open = false;
    };
    std::unordered_map<std::string, std::vector<uint8_t>> vfs_files_;
    std::unordered_map<uint16_t, VirtualOpenFile> vfs_handles_;
    uint16_t next_vfs_handle_ = 16;
    uint16_t dos_env_sel_ = 0;

    uint16_t vfs_open(const std::string& path);
    int32_t vfs_seek(uint16_t handle, int32_t offset, int origin);
    uint32_t vfs_read(uint16_t handle, uint16_t seg, uint16_t off, uint32_t count);
    bool vfs_close(uint16_t handle);

    std::string last_error_;
};

} // namespace encarta
