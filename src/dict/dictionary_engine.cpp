#include "dict/dictionary_engine.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace encarta {

namespace {

// Translate Houghton Mifflin / American Heritage Reference Engine 8-bit pronunciation
// & extended Latin bytes into clean Unicode (IPA / diacritics / typographic punctuation).
std::wstring decode_re_text(const std::string& raw, bool is_pron) {
    std::wstring out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if (c == 0) break;
        if (c < 0x80) {
            out.push_back(static_cast<wchar_t>(c));
            continue;
        }
        if (is_pron) {
            // Microsoft Reference 1 (MSREF1.TTF) / American Heritage Dictionary 3rd Ed. phonetic byte map
            switch (c) {
                case 0x85: out.push_back(L'\u0259'); break; // schwa (ə)
                case 0x91: out.push_back(L'\u2018'); break;
                case 0x92: out.push_back(L'\u2019'); break;
                case 0x93: out.push_back(L'\u2033'); break; // secondary stress (″)
                case 0x94: out.push_back(L'\u2032'); break; // primary stress (′)
                case 0x96: out.push_back(L'\u2013'); break;
                case 0x97: out.push_back(L'\u2014'); break;
                case 0xA2: out.push_back(L'\u0101'); break; // ā
                case 0xA3: out.push_back(L'\u0103'); break; // ă
                case 0xA4: out.push_back(L'\u00E4'); break; // ä
                case 0xA5: out.push_back(L'\u00E2'); break; // â
                case 0xB5: out.push_back(L'\u0115'); break; // ĕ
                case 0xB6: out.push_back(L'\u0113'); break; // ē
                case 0xB7: out.push_back(L'\u00B7'); break; // ·
                case 0xB9: out.push_back(L'\u012D'); break; // ĭ
                case 0xBA: out.push_back(L'\u012B'); break; // ī
                case 0xBB: out.push_back(L'\u014F'); break; // ŏ
                case 0xBC: out.push_back(L'\u014D'); break; // ō
                case 0xBD: out.push_back(L'\u00F4'); break; // ô
                case 0xBE: out.push_back(L'\u016D'); break; // ŭ
                case 0xBF: out.push_back(L'\u016B'); break; // ū
                default:   out.push_back(static_cast<wchar_t>(c)); break;
            }
        } else {
            // Standard CP1252 / Latin-1 characters
            switch (c) {
                case 0x85: out += L"..."; break;
                case 0x91: out.push_back(L'\u2018'); break;
                case 0x92: out.push_back(L'\u2019'); break;
                case 0x93: out.push_back(L'\u201C'); break;
                case 0x94: out.push_back(L'\u201D'); break;
                case 0x95: out.push_back(L'\u2022'); break;
                case 0x96: out.push_back(L'\u2013'); break;
                case 0x97: out.push_back(L'\u2014'); break;
                case 0xA0: out.push_back(L' '); break;
                default:   out.push_back(static_cast<wchar_t>(c)); break;
            }
        }
    }
    return out;
}

std::string clean_headword_for_query(const std::string& raw) {
    std::string out;
    for (unsigned char c : raw) {
        if (std::isalpha(c) || c == '-' || c == '\'' || c == ' ') {
            out.push_back(static_cast<char>(c));
        }
    }
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

std::string wide_to_utf8_simple(const std::wstring& w) {
    std::string out;
    for (wchar_t ch : w) {
        if (ch < 0x80) out.push_back(static_cast<char>(ch));
        else if (ch < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (ch >> 6)));
            out.push_back(static_cast<char>(0x80 | (ch & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xE0 | (ch >> 12)));
            out.push_back(static_cast<char>(0x80 | ((ch >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (ch & 0x3F)));
        }
    }
    return out;
}

} // namespace

bool DictionaryEngine::open(const IsoFilesystem& iso) {
    iso_ = &iso;
    available_ = iso.exists("ENCYC95/DICT/REDLLWIN.DLL") &&
                 iso.exists("ENCYC95/DICT/REN3O410.DAT");
    return available_;
}

bool DictionaryEngine::call_re_memory(uint16_t out_ptr_seg, uint16_t out_ptr_off,
                                      uint16_t parent_seg, uint16_t parent_off,
                                      uint16_t obj_type, uint16_t cmd, uint16_t extra, uint16_t& out_rc) {
    uint32_t dx_ax = 0;
    // Pascal push order from DICT2.EXE: &pOut (seg, off), pParent (seg, off), obj_type, cmd, extra
    std::vector<uint16_t> args = {
        out_ptr_seg, out_ptr_off,
        parent_seg, parent_off,
        obj_type, cmd, extra
    };
    if (!vm_.call_far(fn_remem_seg_, fn_remem_off_, args, dx_ax)) {
        last_error_ = "REMEMORY VM fault: " + vm_.last_error();
        return false;
    }
    out_rc = static_cast<uint16_t>(dx_ax & 0xFFFF);
    return true;
}

bool DictionaryEngine::call_re_fn(uint16_t seg, uint16_t off, uint16_t obj_seg, uint16_t obj_off,
                                  uint16_t cmd1, uint16_t cmd2, uint16_t& out_rc) {
    uint32_t dx_ax = 0;
    std::vector<uint16_t> args = { obj_seg, obj_off, cmd1, cmd2 };
    if (!vm_.call_far(seg, off, args, dx_ax)) {
        last_error_ = "REDLLWIN VM fault: " + vm_.last_error();
        return false;
    }
    out_rc = static_cast<uint16_t>(dx_ax & 0xFFFF);
    return true;
}

bool DictionaryEngine::open_book(DictBook book, const char* vfs_name, BookHandles& bh) {
    uint16_t rc = 0;
    uint16_t base = (book == DictBook::Dictionary) ? 0x0100 : 0x0200;

    // 1. Allocate DB handle (type 0x0208)
    vm_.write32(scratch_sel_, base + 0x00, 0);
    if (!call_re_memory(scratch_sel_, base + 0x00, app_seg_, app_off_, 0x0208, 0x01D6, 0, rc) || rc == 8) {
        last_error_ = "REMEMORY(DB) failed";
        return false;
    }
    bh.db_off = vm_.read16(scratch_sel_, base + 0x00);
    bh.db_seg = vm_.read16(scratch_sel_, base + 0x02);

    // 2. Populate 8-byte ReFileSpec { LPSTR dir, LPSTR filename } (exact DICT2.EXE @24d3..@25d6!)
    uint16_t spec_off = base + 0x30;
    uint16_t dir_off  = base + 0x40;
    uint16_t name_off = base + 0x50;
    vm_.write_cstr(scratch_sel_, dir_off, "C:\\");
    vm_.write_cstr(scratch_sel_, name_off, vfs_name);
    vm_.write16(scratch_sel_, static_cast<uint16_t>(spec_off + 0), dir_off);
    vm_.write16(scratch_sel_, static_cast<uint16_t>(spec_off + 2), scratch_sel_);
    vm_.write16(scratch_sel_, static_cast<uint16_t>(spec_off + 4), name_off);
    vm_.write16(scratch_sel_, static_cast<uint16_t>(spec_off + 6), scratch_sel_);

    vm_.write16(bh.db_seg, static_cast<uint16_t>(bh.db_off + 0x00), spec_off);
    vm_.write16(bh.db_seg, static_cast<uint16_t>(bh.db_off + 0x02), scratch_sel_);
    vm_.write16(bh.db_seg, static_cast<uint16_t>(bh.db_off + 0x04), 0x0080);
    vm_.write32(bh.db_seg, static_cast<uint16_t>(bh.db_off + 0x06), 0);

    // 3. Open database via REDB(g_db, 0x64, 0x1D6)
    if (!call_re_fn(fn_redb_seg_, fn_redb_off_, bh.db_seg, bh.db_off, 0x0064, 0x01D6, rc) || rc == 8) {
        last_error_ = std::string("REDB open failed for ") + vfs_name;
        return false;
    }
    bh.lang_id = vm_.read16(bh.db_seg, static_cast<uint16_t>(bh.db_off + 0x1C));
    bh.max_word_len = vm_.read16(bh.db_seg, static_cast<uint16_t>(bh.db_off + 0x26));
    if (bh.max_word_len == 0 || bh.max_word_len > 120) bh.max_word_len = 80;

    // 4. Allocate Entry (0x0226), Token (0x022B), EntryList (0x021C), and TreeParser (0x024E)
    auto alloc_sub = [&](uint16_t slot, uint16_t type, uint16_t extra, uint16_t& oseg, uint16_t& ooff) -> bool {
        vm_.write32(scratch_sel_, base + slot, 0);
        if (!call_re_memory(scratch_sel_, base + slot, bh.db_seg, bh.db_off, type, 0x01D6, extra, rc) || rc == 8) {
            return false;
        }
        ooff = vm_.read16(scratch_sel_, base + slot);
        oseg = vm_.read16(scratch_sel_, base + slot + 2);
        return oseg != 0;
    };

    if (!alloc_sub(0x04, 0x0226, 0x0201, bh.ent_seg, bh.ent_off)) return false;
    if (!alloc_sub(0x08, 0x022B, 0x0C00, bh.tok_seg, bh.tok_off)) return false;
    if (!alloc_sub(0x0C, 0x021C, 0x0000, bh.lst_seg, bh.lst_off)) return false;
    if (!alloc_sub(0x10, 0x024E, 0x0000, bh.par_seg, bh.par_off)) return false;

    bh.opened = true;
    return true;
}

bool DictionaryEngine::ensure_loaded() {
    std::lock_guard<std::mutex> lock(mtx_);
    if (ready_) return true;
    if (!available_ || !iso_) return false;

    std::vector<uint8_t> dll_raw;
    if (!iso_->read_file("ENCYC95/DICT/REDLLWIN.DLL", dll_raw)) {
        last_error_ = "Failed to read REDLLWIN.DLL from ISO";
        return false;
    }

    // Mount authentic Houghton Mifflin .DAT files directly into Win16Vm memory VFS
    std::vector<uint8_t> dict_raw, thes_raw;
    if (!iso_->read_file("ENCYC95/DICT/REN3O410.DAT", dict_raw)) {
        last_error_ = "Failed to read REN3O410.DAT from ISO";
        return false;
    }
    vm_.mount_virtual_file("REN3O410.DAT", std::move(dict_raw));
    if (iso_->read_file("ENCYC95/DICT/RENTF330.DAT", thes_raw)) {
        vm_.mount_virtual_file("RENTF330.DAT", std::move(thes_raw));
    }

    if (!vm_.load_ne_dll(dll_raw.data(), dll_raw.size())) {
        last_error_ = "Win16Vm failed to load REDLLWIN.DLL: " + vm_.last_error();
        return false;
    }

    if (!vm_.get_export(2,  fn_reapp_seg_,    fn_reapp_off_) ||
        !vm_.get_export(3,  fn_redb_seg_,     fn_redb_off_) ||
        !vm_.get_export(5,  fn_reentlst_seg_, fn_reentlst_off_) ||
        !vm_.get_export(6,  fn_reentry_seg_,  fn_reentry_off_) ||
        !vm_.get_export(9,  fn_remem_seg_,    fn_remem_off_) ||
        !vm_.get_export(10, fn_reetpar1_seg_, fn_reetpar1_off_) ||
        !vm_.get_export(11, fn_reetpar2_seg_, fn_reetpar2_off_) ||
        !vm_.get_export(12, fn_retoken_seg_,  fn_retoken_off_)) {
        last_error_ = "Missing required REDLLWIN.DLL exports";
        return false;
    }

    scratch_sel_ = vm_.global_alloc(0, 4096);
    if (!scratch_sel_) {
        last_error_ = "Failed to allocate Win16Vm scratch segment";
        return false;
    }

    // Initialize RE Application (exact DICT2.EXE @2441..@2460)
    uint16_t rc = 0;
    vm_.write32(scratch_sel_, 0x0010, 0);
    if (!call_re_memory(scratch_sel_, 0x0010, 0, 0, 0x01FE, 0x01D6, 0, rc) || rc == 8) {
        last_error_ = "REMEMORY(APP) failed";
        return false;
    }
    app_off_ = vm_.read16(scratch_sel_, 0x0010);
    app_seg_ = vm_.read16(scratch_sel_, 0x0012);
    if (!call_re_fn(fn_reapp_seg_, fn_reapp_off_, app_seg_, app_off_, 0x0064, 0x01D6, rc) || rc == 8) {
        last_error_ = "REAPP init failed";
        return false;
    }

    // Open Dictionary (REN3O410.DAT) and Thesaurus (RENTF330.DAT) simultaneously!
    if (!open_book(DictBook::Dictionary, "REN3O410.DAT", books_[0])) {
        return false;
    }
    // Thesaurus is optional if missing, but always present on Encarta 95 CD
    open_book(DictBook::Thesaurus, "RENTF330.DAT", books_[1]);

    ready_ = true;
    return true;
}

bool DictionaryEngine::decode_entry_tokens(BookHandles& bh, DictBook book, uint32_t entry_id, DictEntry& out_entry) {
    out_entry = {};
    out_entry.entry_id = entry_id;
    out_entry.book = book;

    // Exact DICT2.EXE @2b28..@2b9a RETOKEN loop!
    vm_.write32(bh.tok_seg, static_cast<uint16_t>(bh.tok_off + 0x00), entry_id);
    vm_.write16(bh.tok_seg, static_cast<uint16_t>(bh.tok_off + 0x04), bh.lang_id);
    vm_.write32(bh.tok_seg, static_cast<uint16_t>(bh.tok_off + 0x06), 0);

    int prev_field = -1;
    bool got_any = false;
    bool in_parens = false;
    bool prev_ended_space = true;
    for (int chunk = 0; chunk < 64; ++chunk) {
        vm_.write16(bh.tok_seg, static_cast<uint16_t>(bh.tok_off + 0x34), 0);
        uint16_t rc = 0;
        if (!call_re_fn(fn_retoken_seg_, fn_retoken_off_, bh.tok_seg, bh.tok_off, 0x01EF, 0x01EA, rc)) {
            break;
        }
        if (rc == 8) break;

        uint16_t tok_cnt = vm_.read16(bh.tok_seg, static_cast<uint16_t>(bh.tok_off + 0x3C));
        uint16_t arr_off = vm_.read16(bh.tok_seg, static_cast<uint16_t>(bh.tok_off + 0x42));
        uint16_t arr_seg = vm_.read16(bh.tok_seg, static_cast<uint16_t>(bh.tok_off + 0x44));

        for (uint16_t i = 0; i < tok_cnt; ++i) {
            uint16_t toff = static_cast<uint16_t>(arr_off + i * 9);
            uint16_t s_off = vm_.read16(arr_seg, toff);
            uint16_t s_seg = vm_.read16(arr_seg, static_cast<uint16_t>(toff + 2));
            uint8_t  s_len = vm_.read8(arr_seg, static_cast<uint16_t>(toff + 4));
            uint8_t  ftype = vm_.read8(arr_seg, static_cast<uint16_t>(toff + 5));
            uint8_t  flags = vm_.read8(arr_seg, static_cast<uint16_t>(toff + 7));
            uint8_t  style = vm_.read8(arr_seg, static_cast<uint16_t>(toff + 8));

            std::string raw;
            raw.reserve(s_len);
            for (uint8_t k = 0; k < s_len; ++k) {
                uint8_t ch = vm_.read8(s_seg, static_cast<uint16_t>(s_off + k));
                if (ch == 0) break;
                raw.push_back(static_cast<char>(ch));
            }
            // Normalize any embedded leading/trailing spaces inside `raw` so typography never double-spaces or splits "1."!
            bool had_lead_sp  = (!raw.empty() && raw.front() == ' ');
            bool had_trail_sp = (!raw.empty() && raw.back() == ' ');
            while (!raw.empty() && raw.front() == ' ') raw.erase(raw.begin());
            while (!raw.empty() && raw.back() == ' ')  raw.pop_back();
            if (raw.empty()) continue;

            if (raw == "(") in_parens = true;
            bool is_pron = ((flags & 0x80) != 0) || (in_parens && ftype <= 2);
            bool is_stress_tok = (raw.size() == 1 && (static_cast<unsigned char>(raw[0]) == 0x93 || static_cast<unsigned char>(raw[0]) == 0x94));
            if (raw == ")") in_parens = false;

            bool nl = false;
            if (flags & 0x04) {
                if (ftype == 1 || ftype == 4 || ftype == 5 || (ftype == 3 && prev_field == 8)) {
                    nl = got_any;
                }
                prev_field = ftype;
            }

            // Crisp single-space typography (never double spaces, glue before punctuation, inside pronunciations & run-on stress marks)
            bool is_punct_close = (raw.size() == 1 && (raw[0] == '.' || raw[0] == ',' || raw[0] == ';' || raw[0] == ':' || raw[0] == ')' || raw[0] == ']' || raw[0] == '?' || raw[0] == '!'));
            if ((is_punct_close || is_stress_tok) && !nl && !out_entry.spans.empty() && !out_entry.spans.back().text.empty() &&
                out_entry.spans.back().text.back() == L' ') {
                out_entry.spans.back().text.pop_back();
                if (!out_entry.plain_text.empty() && out_entry.plain_text.back() == ' ') {
                    out_entry.plain_text.pop_back();
                }
                prev_ended_space = false;
            }
            bool need_lead_space  = got_any && !nl && !prev_ended_space && !is_punct_close && !is_pron && !is_stress_tok &&
                                    (had_lead_sp || (flags & 0x40) != 0 || (ftype == 1 && (style & 2) != 0));
            bool need_trail_space = (had_trail_sp || (flags & 0x02) != 0) && raw != "(" && raw != "[" && !is_pron && !is_stress_tok;
            if (raw == "(" && got_any && !prev_ended_space) need_lead_space = true;
            if (is_punct_close && (raw[0] == ',' || raw[0] == ';' || raw[0] == '.')) need_trail_space = true;

            std::wstring wtxt = decode_re_text(raw, is_pron || is_stress_tok);
            if (out_entry.headword.empty() && (ftype == 0 || !got_any)) {
                // First token (ftype == 0) is the authentic syllabified headword (e.g. "en·cy·clo·pe·di·a")
                out_entry.headword = wide_to_utf8_simple(wtxt);
            }

            DictSpan sp;
            sp.text = (need_lead_space ? L" " : L"") + wtxt + (need_trail_space ? L" " : L"");
            sp.field_type = ftype;
            sp.style = static_cast<uint8_t>(style | (is_pron ? 8 : 0));
            sp.new_line = nl;
            sp.is_headword = (ftype == 0);
            sp.is_pronunciation = is_pron;

            if (nl) {
                out_entry.plain_text += "\n";
                prev_ended_space = true;
            }
            out_entry.plain_text += wide_to_utf8_simple(sp.text);
            prev_ended_space = (!sp.text.empty() && (sp.text.back() == L' ' || sp.text.back() == L'(' || sp.text.back() == L'['));
            out_entry.spans.push_back(std::move(sp));
            got_any = true;
        }

        if (rc != 0) break;
    }

    // Close RETOKEN stream cleanly (DICT2.EXE @2b9a)
    uint16_t rc_close = 0;
    call_re_fn(fn_retoken_seg_, fn_retoken_off_, bh.tok_seg, bh.tok_off, 0x01EF, 0x01E0, rc_close);

    out_entry.valid = got_any;
    return got_any;
}

bool DictionaryEngine::decode_thesaurus_tree(BookHandles& bh, DictEntry& out_entry) {
    out_entry = {};
    out_entry.book = DictBook::Thesaurus;

    // Exact DICT2.EXE @2bb4..@2c25: initialize g_etpar from g_db & g_entlst
    uint16_t hw_off  = vm_.read16(bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x17));
    uint16_t hw_seg  = vm_.read16(bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x19));
    uint16_t cnt     = vm_.read16(bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x1B));
    uint16_t ids_off = vm_.read16(bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x1D));
    uint16_t ids_seg = vm_.read16(bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x1F));

    vm_.write16(bh.par_seg, static_cast<uint16_t>(bh.par_off + 0x00), bh.db_off);
    vm_.write16(bh.par_seg, static_cast<uint16_t>(bh.par_off + 0x02), bh.db_seg);
    vm_.write16(bh.par_seg, static_cast<uint16_t>(bh.par_off + 0x04), hw_off);
    vm_.write16(bh.par_seg, static_cast<uint16_t>(bh.par_off + 0x06), hw_seg);
    vm_.write16(bh.par_seg, static_cast<uint16_t>(bh.par_off + 0x08), ids_off);
    vm_.write16(bh.par_seg, static_cast<uint16_t>(bh.par_off + 0x0A), ids_seg);
    vm_.write16(bh.par_seg, static_cast<uint16_t>(bh.par_off + 0x0C), cnt);

    uint16_t rc = 0;
    if (!call_re_fn(fn_reetpar2_seg_, fn_reetpar2_off_, bh.par_seg, bh.par_off, 0x01EA, 0x01D6, rc) || rc == 8) {
        last_error_ = "REETPAR2(0x1EA,0x1D6) failed for Thesaurus";
        return false;
    }

    uint16_t root_off = vm_.read16(bh.par_seg, static_cast<uint16_t>(bh.par_off + 0x22));
    uint16_t root_seg = vm_.read16(bh.par_seg, static_cast<uint16_t>(bh.par_off + 0x24));
    if (root_seg == 0) return false;

    uint16_t sense_cnt  = vm_.read16(root_seg, static_cast<uint16_t>(root_off + 0x0C));
    uint16_t senses_off = vm_.read16(root_seg, static_cast<uint16_t>(root_off + 0x12));
    uint16_t senses_seg = vm_.read16(root_seg, static_cast<uint16_t>(root_off + 0x14));

    std::string head = vm_.read_cstr(hw_seg, hw_off, 128);
    out_entry.headword = head;
    out_entry.entry_id = ids_seg ? vm_.read32(ids_seg, ids_off) : 0;

    auto add_span = [&](const std::string& txt, uint8_t ftype, uint8_t style, bool nl) {
        if (txt.empty()) return;
        DictSpan sp;
        sp.text = decode_re_text(txt, false);
        sp.field_type = ftype;
        sp.style = style;
        sp.new_line = nl;
        sp.is_headword = (ftype == 1);
        if (nl && !out_entry.plain_text.empty()) out_entry.plain_text += "\n";
        out_entry.plain_text += txt;
        out_entry.spans.push_back(std::move(sp));
    };

    if (!head.empty()) add_span(head, 1, 1, false);

    int loaded_sense = -1;
    for (uint16_t si = 0; si < sense_cnt && si < 24; ++si) {
        // Load sense entry (DICT2.EXE @2944..@2a96)
        vm_.write16(root_seg, static_cast<uint16_t>(root_off + 0x0E), si);
        uint16_t sn_off = vm_.read16(senses_seg, static_cast<uint16_t>(senses_off + si * 4));
        uint16_t sn_seg = vm_.read16(senses_seg, static_cast<uint16_t>(senses_off + si * 4 + 2));
        if (sn_seg == 0) continue;

        if (loaded_sense >= 0) {
            vm_.write16(bh.par_seg, static_cast<uint16_t>(bh.par_off + 0x0E), static_cast<uint16_t>(loaded_sense));
            call_re_fn(fn_reetpar2_seg_, fn_reetpar2_off_, bh.par_seg, bh.par_off, 0x01EF, 0x01E0, rc);
        }

        uint32_t sense_eid = vm_.read32(sn_seg, static_cast<uint16_t>(sn_off + 0x0C));
        vm_.write32(bh.ent_seg, static_cast<uint16_t>(bh.ent_off + 0x00), sense_eid);
        vm_.write16(bh.ent_seg, static_cast<uint16_t>(bh.ent_off + 0x04), bh.lang_id);
        vm_.write32(bh.ent_seg, static_cast<uint16_t>(bh.ent_off + 0x08), 0);

        if (!call_re_fn(fn_reentry_seg_, fn_reentry_off_, bh.ent_seg, bh.ent_off, 0x01EF, 0x01D6, rc) || rc == 8) {
            continue;
        }
        for (int iter = 0; iter < 16; ++iter) {
            uint32_t ent_ptr = vm_.read32(bh.ent_seg, static_cast<uint16_t>(bh.ent_off + 0x1A));
            vm_.write32(bh.par_seg, static_cast<uint16_t>(bh.par_off + 0x19), ent_ptr);
            vm_.write16(bh.par_seg, static_cast<uint16_t>(bh.par_off + 0x0E), si);
            uint16_t b_off = vm_.read16(bh.ent_seg, static_cast<uint16_t>(bh.ent_off + 0x14));
            uint16_t b_seg = vm_.read16(bh.ent_seg, static_cast<uint16_t>(bh.ent_off + 0x16));
            bool done = (b_seg != 0 && vm_.read16(b_seg, static_cast<uint16_t>(b_off + 2)) == 0xFEA0);
            vm_.write8(bh.par_seg, static_cast<uint16_t>(bh.par_off + 0x1D), done ? 1 : 0);
            call_re_fn(fn_reetpar2_seg_, fn_reetpar2_off_, bh.par_seg, bh.par_off, 0x01EF, 0x01AE, rc);
            if (done) break;
            if (!call_re_fn(fn_reentry_seg_, fn_reentry_off_, bh.ent_seg, bh.ent_off, 0x01EF, 0x01AE, rc) || rc == 8) break;
        }
        loaded_sense = si;

        // Refresh sense pointer and read POS + Meaning Gloss + Synonyms!
        uint16_t pos_off = vm_.read16(sn_seg, static_cast<uint16_t>(sn_off + 0x04));
        uint16_t pos_seg = vm_.read16(sn_seg, static_cast<uint16_t>(sn_off + 0x06));
        uint16_t gls_off = vm_.read16(sn_seg, static_cast<uint16_t>(sn_off + 0x00));
        uint16_t gls_seg = vm_.read16(sn_seg, static_cast<uint16_t>(sn_off + 0x02));
        std::string pos = pos_seg ? vm_.read_cstr(pos_seg, pos_off, 64) : "";
        std::string gls = gls_seg ? vm_.read_cstr(gls_seg, gls_off, 256) : "";

        add_span(std::to_string(si + 1) + ". ", 3, 1, true);
        if (!pos.empty()) add_span(pos + " ", 3, 2, false);
        if (!gls.empty()) add_span(gls, 8, 0, false);

        uint16_t syn_cnt = vm_.read16(sn_seg, static_cast<uint16_t>(sn_off + 0x10));
        uint16_t syn_off = vm_.read16(sn_seg, static_cast<uint16_t>(sn_off + 0x12));
        uint16_t syn_seg = vm_.read16(sn_seg, static_cast<uint16_t>(sn_off + 0x14));
        if (syn_seg != 0 && syn_cnt > 0) {
            add_span("   Synonyms: ", 4, 1, true);
            std::string slist;
            for (uint16_t k = 0; k < syn_cnt && k < 64; ++k) {
                uint16_t item_off = vm_.read16(syn_seg, static_cast<uint16_t>(syn_off + k * 4));
                uint16_t item_seg = vm_.read16(syn_seg, static_cast<uint16_t>(syn_off + k * 4 + 2));
                if (item_seg == 0) continue;
                uint16_t w_off = vm_.read16(item_seg, static_cast<uint16_t>(item_off + 0));
                uint16_t w_seg = vm_.read16(item_seg, static_cast<uint16_t>(item_off + 2));
                uint16_t n_off = vm_.read16(item_seg, static_cast<uint16_t>(item_off + 4));
                uint16_t n_seg = vm_.read16(item_seg, static_cast<uint16_t>(item_off + 6));
                std::string sw = w_seg ? vm_.read_cstr(w_seg, w_off, 96) : "";
                std::string sn = n_seg ? vm_.read_cstr(n_seg, n_off, 64) : "";
                if (sw.empty()) continue;
                if (!slist.empty()) slist += ", ";
                slist += sw;
                if (!sn.empty()) {
                    if (sn[0] == '*') slist += sn;
                    else slist += " (" + sn + ")";
                }
                std::string cand = clean_headword_for_query(sw);
                if (cand.size() >= 2 && std::find(out_entry.synonyms.begin(), out_entry.synonyms.end(), cand) == out_entry.synonyms.end() &&
                    out_entry.synonyms.size() < 48) {
                    out_entry.synonyms.push_back(cand);
                }
            }
            add_span(slist, 8, 0, false);
        }
    }

    // Release active sense + Thesaurus tree cleanly (DICT2.EXE @2ac4..@2b11)
    if (loaded_sense >= 0) {
        vm_.write16(bh.par_seg, static_cast<uint16_t>(bh.par_off + 0x0E), static_cast<uint16_t>(loaded_sense));
        call_re_fn(fn_reetpar2_seg_, fn_reetpar2_off_, bh.par_seg, bh.par_off, 0x01EF, 0x01E0, rc);
    }
    call_re_fn(fn_reetpar2_seg_, fn_reetpar2_off_, bh.par_seg, bh.par_off, 0x01EA, 0x01E0, rc);

    out_entry.valid = (sense_cnt > 0 && !out_entry.spans.empty());
    return out_entry.valid;
}

bool DictionaryEngine::lookup_word(DictBook book, const std::string& query, DictEntry& out_entry,
                                   std::vector<DictHeadword>* out_nearby) {
    if (!ensure_loaded()) return false;
    std::lock_guard<std::mutex> lock(mtx_);

    auto& bh = books_[static_cast<int>(book)];
    if (!bh.opened) {
        last_error_ = "Requested dictionary/thesaurus book is not open";
        return false;
    }

    // Prepare lowercase clean query string inside g_entlst's own input buffer (DICT2.EXE @2802..@28d8)
    std::string q = query;
    while (!q.empty() && std::isspace(static_cast<unsigned char>(q.front()))) q.erase(q.begin());
    while (!q.empty() && std::isspace(static_cast<unsigned char>(q.back()))) q.pop_back();
    if (q.empty()) q = "encyclopedia";
    if (q.size() >= bh.max_word_len) q.resize(bh.max_word_len - 1);

    uint16_t wbuf_off = vm_.read16(bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x00));
    uint16_t wbuf_seg = vm_.read16(bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x02));
    vm_.write_cstr(wbuf_seg, wbuf_off, q);

    vm_.write16(bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x04), 0);
    vm_.write8 (bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x06), 1);
    vm_.write16(bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x07), bh.lang_id);
    vm_.write32(bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x09), 0);

    uint16_t rc = 0;
    if (!call_re_fn(fn_reentlst_seg_, fn_reentlst_off_, bh.lst_seg, bh.lst_off, 0x00F0, 0x01D6, rc)) {
        return false;
    }

    // If exact lookup failed/returned non-zero error (or zero entries), retry with lowercase or trimmed stem!
    uint16_t cnt = vm_.read16(bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x1B));
    if (rc != 0 || cnt == 0) {
        std::string ql = q;
        for (char& c : ql) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        vm_.write_cstr(wbuf_seg, wbuf_off, ql);
        vm_.write16(bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x04), 0);
        call_re_fn(fn_reentlst_seg_, fn_reentlst_off_, bh.lst_seg, bh.lst_off, 0x00F0, 0x01D6, rc);
        cnt = vm_.read16(bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x1B));
    }

    // Read entry ID array at *(FAR PTR*)(g_entlst + 0x1D)
    uint16_t ids_off = vm_.read16(bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x1D));
    uint16_t ids_seg = vm_.read16(bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x1F));
    if (ids_seg == 0 || cnt == 0) {
        // Retry with shorter prefix to find closest alphabetical entry
        std::string pref = q;
        while (pref.size() > 1 && (ids_seg == 0 || cnt == 0)) {
            pref.pop_back();
            vm_.write_cstr(wbuf_seg, wbuf_off, pref);
            vm_.write16(bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x04), 0);
            call_re_fn(fn_reentlst_seg_, fn_reentlst_off_, bh.lst_seg, bh.lst_off, 0x00F0, 0x01D6, rc);
            cnt = vm_.read16(bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x1B));
            ids_off = vm_.read16(bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x1D));
            ids_seg = vm_.read16(bh.lst_seg, static_cast<uint16_t>(bh.lst_off + 0x1F));
        }
    }

    if (ids_seg == 0 || cnt == 0) {
        last_error_ = "No dictionary entry found for '" + query + "'";
        return false;
    }

    uint32_t first_id = vm_.read32(ids_seg, ids_off);
    bool ok = (book == DictBook::Thesaurus)
            ? decode_thesaurus_tree(bh, out_entry)
            : decode_entry_tokens(bh, book, first_id, out_entry);

    if (out_nearby) {
        out_nearby->clear();
        if (book == DictBook::Thesaurus) {
            if (ok && !out_entry.headword.empty()) out_nearby->push_back({first_id, out_entry.headword});
        } else {
            uint16_t n = std::min<uint16_t>(cnt, 24);
            for (uint16_t i = 0; i < n; ++i) {
                uint32_t eid = vm_.read32(ids_seg, static_cast<uint16_t>(ids_off + i * 4));
                if (i == 0 && ok && !out_entry.headword.empty()) {
                    out_nearby->push_back({eid, out_entry.headword});
                } else {
                    DictEntry tmp;
                    if (decode_entry_tokens(bh, book, eid, tmp) && !tmp.headword.empty()) {
                        out_nearby->push_back({eid, tmp.headword});
                    }
                }
            }
        }
    }

    return ok;
}

bool DictionaryEngine::load_entry(DictBook book, uint32_t entry_id, DictEntry& out_entry) {
    if (!ensure_loaded()) return false;
    std::lock_guard<std::mutex> lock(mtx_);
    auto& bh = books_[static_cast<int>(book)];
    if (!bh.opened) return false;
    return decode_entry_tokens(bh, book, entry_id, out_entry);
}

} // namespace encarta
