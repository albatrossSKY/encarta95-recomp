#pragma once

#include "core/iso_fs.h"
#include "recomp/win16_vm.h"

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace encarta {

enum class DictBook {
    Dictionary = 0, // REN3O410.DAT — American Heritage Dictionary, 3rd Ed.
    Thesaurus  = 1  // RENTF330.DAT — Roget's II: The New Thesaurus
};

struct DictSpan {
    std::wstring text;
    uint8_t field_type = 0; // RE token field (1=headword, 3=pos/sense, 4/5=section, 8=def, etc.)
    uint8_t style = 0;      // bit0=bold, bit1=italic, bit2=smallcaps, bit3=pronunciation
    bool new_line = false;
    bool is_headword = false;
    bool is_pronunciation = false;
};

struct DictHeadword {
    uint32_t entry_id = 0;
    std::string word;
};

struct DictEntry {
    uint32_t entry_id = 0;
    DictBook book = DictBook::Dictionary;
    std::string headword;
    std::vector<DictSpan> spans;
    std::string plain_text;
    std::vector<std::string> synonyms; // clickable related/synonym words
    bool valid = false;
};

// Authentic 1:1 Houghton Mifflin Reference Engine wrapper executing REDLLWIN.DLL
// directly inside our C++20 Win16Vm against in-memory REN3O410.DAT & RENTF330.DAT
// streamed straight from disk01.iso (zero temp files, zero copyrighted code in repo).
class DictionaryEngine {
public:
    DictionaryEngine() = default;
    ~DictionaryEngine() = default;

    // Verifies ENCYC95/DICT/* presence on the ISO (does not boot VM until ensure_loaded()).
    bool open(const IsoFilesystem& iso);
    void close() { available_ = false; ready_ = false; iso_ = nullptr; }
    bool is_available() const { return available_; }
    bool is_ready() const { return ready_; }

    // Boots Win16Vm with REDLLWIN.DLL + mounts REN3O410.DAT & RENTF330.DAT in memory.
    bool ensure_loaded();

    // Looks up matching/nearby headwords in Dictionary or Thesaurus.
    bool lookup_word(DictBook book, const std::string& query, DictEntry& out_entry,
                     std::vector<DictHeadword>* out_nearby = nullptr);

    // Loads a specific entry by its Reference Engine entry_id.
    bool load_entry(DictBook book, uint32_t entry_id, DictEntry& out_entry);

    // Quick debug/diagnostic info.
    const std::string& last_error() const { return last_error_; }

private:
    struct BookHandles {
        uint16_t db_seg = 0, db_off = 0;
        uint16_t tok_seg = 0, tok_off = 0;
        uint16_t ent_seg = 0, ent_off = 0;
        uint16_t lst_seg = 0, lst_off = 0;
        uint16_t par_seg = 0, par_off = 0;
        uint16_t lang_id = 0;
        uint16_t max_word_len = 80;
        bool opened = false;
    };

    bool call_re_memory(uint16_t out_ptr_seg, uint16_t out_ptr_off,
                        uint16_t parent_seg, uint16_t parent_off,
                        uint16_t obj_type, uint16_t cmd, uint16_t extra, uint16_t& out_rc);
    bool call_re_fn(uint16_t seg, uint16_t off, uint16_t obj_seg, uint16_t obj_off,
                    uint16_t cmd1, uint16_t cmd2, uint16_t& out_rc);
    bool open_book(DictBook book, const char* vfs_name, BookHandles& out_h);
    bool decode_entry_tokens(BookHandles& bh, DictBook book, uint32_t entry_id, DictEntry& out_entry);
    bool decode_thesaurus_tree(BookHandles& bh, DictEntry& out_entry);

    const IsoFilesystem* iso_ = nullptr;
    bool available_ = false;
    bool ready_ = false;
    mutable std::mutex mtx_;

    Win16Vm vm_;
    // Exported REDLLWIN.DLL entry points
    uint16_t fn_reapp_seg_ = 0, fn_reapp_off_ = 0;
    uint16_t fn_redb_seg_ = 0, fn_redb_off_ = 0;
    uint16_t fn_reentlst_seg_ = 0, fn_reentlst_off_ = 0;
    uint16_t fn_reentry_seg_ = 0, fn_reentry_off_ = 0;
    uint16_t fn_remem_seg_ = 0, fn_remem_off_ = 0;
    uint16_t fn_reetpar1_seg_ = 0, fn_reetpar1_off_ = 0;
    uint16_t fn_reetpar2_seg_ = 0, fn_reetpar2_off_ = 0;
    uint16_t fn_retoken_seg_ = 0, fn_retoken_off_ = 0;

    // Persistent scratch global block inside VM for pointer outputs & filename strings
    uint16_t scratch_sel_ = 0;
    uint16_t app_seg_ = 0, app_off_ = 0;
    BookHandles books_[2]{};
    std::string last_error_;
};

} // namespace encarta
