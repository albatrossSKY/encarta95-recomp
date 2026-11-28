#include "gfx/blend2d/text_engine.h"
#include "core/text_codec.h"

#include <hb.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>

namespace encarta::gfx {

static_assert(sizeof(wchar_t) == 4, "this backend expects UTF-32 wchar_t; Windows uses gfx/d2d");

namespace {

constexpr float kItalicShear = 0.21f;

std::string lower_ascii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

// Windows font names the UI asks for, mapped to the bundled metric-compatible fonts.
std::string substitute_family(const std::string& family) {
    std::string f = lower_ascii(family);
    if (f == "segoe ui") return "selawik";
    if (f == "georgia") return "gelasio";
    return f;
}

BLRgba32 to_rgba(Color c) {
    auto u8 = [](float v) { return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    return BLRgba32(u8(c.r), u8(c.g), u8(c.b), u8(c.a));
}

bool is_invisible(uint32_t cp) {
    return cp == 0xFE0E || cp == 0xFE0F || cp == 0x200D || cp == 0x00AD || cp == '\r';
}

} // namespace

// ---------------------------------------------------------------------------
// Fonts

FontFace::~FontFace() {
    if (shaper) hb_font_destroy(shaper);
}

bool FontFace::has_glyph(uint32_t codepoint) const {
    hb_codepoint_t glyph = 0;
    return hb_font_get_nominal_glyph(shaper, codepoint, &glyph) && glyph != 0;
}

const BLFont& FontFace::at_size(float size) {
    auto it = sizes.find(size);
    if (it == sizes.end()) {
        BLFont font;
        font.create_from_face(face, size);
        it = sizes.emplace(size, std::move(font)).first;
    }
    return it->second;
}

FontFace* FontLibrary::add(std::vector<uint8_t> bytes, const std::string& family, FontWeight weight, bool italic) {
    auto f = std::make_unique<FontFace>();
    f->family = family;
    f->weight = weight;
    f->italic = italic;
    f->bytes = std::make_shared<std::vector<uint8_t>>(std::move(bytes));
    if (f->bytes->empty()) return nullptr;
    if (f->data.create_from_data(f->bytes->data(), f->bytes->size()) != BL_SUCCESS) return nullptr;
    if (f->face.create_from_data(f->data, 0) != BL_SUCCESS) return nullptr;

    hb_blob_t* blob = hb_blob_create(reinterpret_cast<const char*>(f->bytes->data()),
                                     static_cast<unsigned>(f->bytes->size()), HB_MEMORY_MODE_READONLY, nullptr, nullptr);
    hb_face_t* hb_face = hb_face_create(blob, 0);
    f->units_per_em = static_cast<float>(hb_face_get_upem(hb_face));
    f->shaper = hb_font_create(hb_face);
    hb_face_destroy(hb_face);
    hb_blob_destroy(blob);

    faces_.push_back(std::move(f));
    return faces_.back().get();
}

bool FontLibrary::load(const std::filesystem::path& dir) {
    auto file = [&](const char* name, const char* family, FontWeight weight, bool italic) -> FontFace* {
        std::ifstream in(dir / name, std::ios::binary);
        if (!in) return nullptr;
        std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        return add(std::move(bytes), family, weight, italic);
    };

    FontFace* ui = file("selawk.ttf", "selawik", FontWeight::Normal, false);
    file("selawksb.ttf", "selawik", FontWeight::SemiBold, false);
    file("selawkb.ttf", "selawik", FontWeight::Bold, false);
    file("Gelasio-Regular.ttf", "gelasio", FontWeight::Normal, false);
    file("Gelasio-Bold.ttf", "gelasio", FontWeight::Bold, false);
    file("Gelasio-Italic.ttf", "gelasio", FontWeight::Normal, true);
    file("Gelasio-BoldItalic.ttf", "gelasio", FontWeight::Bold, true);
    FontFace* symbols = file("DejaVuSans.ttf", "dejavu sans", FontWeight::Normal, false);
    FontFace* emoji = file("NotoEmoji.ttf", "noto emoji", FontWeight::Normal, false);

    for (FontFace* f : {ui, symbols, emoji}) {
        if (f) fallbacks_.push_back(f);
    }
    return ui != nullptr;
}

bool FontLibrary::add_memory_font(const std::vector<uint8_t>& truetype) {
    FontFace* f = add(truetype, "", FontWeight::Normal, false);
    if (!f) return false;
    const BLString& name = f->face.family_name();
    f->family = lower_ascii(std::string(name.data(), name.size()));
    return true;
}

FontFace* FontLibrary::match(const std::string& family, FontWeight weight, bool italic) const {
    const std::string wanted = substitute_family(family);
    FontFace* best = nullptr;
    int best_score = 0;
    for (const auto& f : faces_) {
        if (f->family != wanted) continue;
        // Italic matters more than weight; prefer the nearest weight.
        int score = (f->italic == italic ? 0 : 1000) +
                    std::abs(static_cast<int>(f->weight) - static_cast<int>(weight));
        if (!best || score < best_score) {
            best = f.get();
            best_score = score;
        }
    }
    if (best) return best;
    if (wanted != "selawik") return match("selawik", weight, italic);
    return fallbacks_.empty() ? nullptr : fallbacks_.front();
}

FontFace* FontLibrary::for_codepoint(FontFace* preferred, uint32_t codepoint) const {
    if (preferred && preferred->has_glyph(codepoint)) return preferred;
    for (FontFace* f : fallbacks_) {
        if (f->has_glyph(codepoint)) return f;
    }
    return preferred;
}

// ---------------------------------------------------------------------------
// Layout

Blend2DTextLayout::Blend2DTextLayout(const FontLibrary& fonts, std::wstring text, const Blend2DTextFormat& format,
                                     float max_width, float max_height)
    : fonts_(fonts), text_(std::move(text)), desc_(format.desc), max_width_(max_width), max_height_(max_height) {
    families_.push_back(format.family);
    CharStyle base;
    base.weight = desc_.weight;
    base.italic = desc_.style == FontStyle::Italic;
    styles_.assign(text_.size(), base);
}

template <class Fn>
void Blend2DTextLayout::apply(TextRange range, Fn&& fn) {
    size_t end = std::min(styles_.size(), static_cast<size_t>(range.start) + range.length);
    for (size_t i = range.start; i < end; ++i) fn(styles_[i]);
}

void Blend2DTextLayout::set_line_spacing(float spacing, float baseline) {
    spacing_ = spacing;
    baseline_factor_ = baseline;
    dirty_ = true;
}

void Blend2DTextLayout::set_font_family(const std::wstring& family, TextRange range) {
    families_.push_back(encarta::wide_to_utf8(family));
    int idx = static_cast<int>(families_.size()) - 1;
    apply(range, [idx](CharStyle& s) { s.family = idx; });
    dirty_ = true;
}

void Blend2DTextLayout::set_font_weight(FontWeight weight, TextRange range) {
    apply(range, [weight](CharStyle& s) { s.weight = weight; });
    dirty_ = true;
}

void Blend2DTextLayout::set_font_style(FontStyle style, TextRange range) {
    apply(range, [style](CharStyle& s) { s.italic = style == FontStyle::Italic; });
    dirty_ = true;
}

void Blend2DTextLayout::set_underline(bool underline, TextRange range) {
    apply(range, [underline](CharStyle& s) { s.underline = underline; });
}

void Blend2DTextLayout::set_color(Color color, TextRange range) {
    apply(range, [color](CharStyle& s) { s.color = color; });
}

void Blend2DTextLayout::ensure_layout() const {
    if (!dirty_) return;
    dirty_ = false;
    shape();
    break_lines();
    if (desc_.single_line_ellipsis) apply_ellipsis();
}

void Blend2DTextLayout::shape() const {
    glyphs_.clear();
    clusters_.clear();

    // Split into runs that share one face and synthetic style, then shape each.
    uint32_t run_start = 0;
    FontFace* run_face = nullptr;
    bool run_italic = false;
    const uint32_t n = static_cast<uint32_t>(text_.size());

    auto flush = [&](uint32_t end) {
        if (end > run_start && run_face) shape_run(run_start, end, run_face, run_italic);
        run_start = end;
    };

    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t cp = static_cast<uint32_t>(text_[i]);
        const CharStyle& st = styles_[i];

        if (cp == '\n') {
            flush(i);
            Cluster c;
            c.text_start = i;
            c.text_end = i + 1;
            c.is_newline = true;
            c.glyph_begin = c.glyph_end = static_cast<uint32_t>(glyphs_.size());
            clusters_.push_back(c);
            run_start = i + 1;
            run_face = nullptr;
            continue;
        }

        FontFace* preferred = fonts_.match(families_[st.family], st.weight, st.italic);
        // Spaces and invisible characters stay with the current run.
        FontFace* face = (run_face && (cp == ' ' || is_invisible(cp))) ? run_face : fonts_.for_codepoint(preferred, cp);
        const bool synth = st.italic && face && !face->italic;
        if (face != run_face || synth != run_italic) {
            flush(i);
            run_face = face;
            run_italic = synth;
        }
    }
    flush(n);
}

void Blend2DTextLayout::shape_run(uint32_t start, uint32_t end, FontFace* face, bool synthetic_italic) const {
    hb_buffer_t* buf = hb_buffer_create();
    hb_buffer_add_utf32(buf, reinterpret_cast<const uint32_t*>(text_.data()), static_cast<int>(text_.size()),
                        start, static_cast<int>(end - start));
    hb_buffer_guess_segment_properties(buf);
    hb_buffer_set_direction(buf, HB_DIRECTION_LTR);
    hb_shape(face->shaper, buf, nullptr, 0);

    unsigned count = 0;
    const hb_glyph_info_t* info = hb_buffer_get_glyph_infos(buf, &count);
    const hb_glyph_position_t* pos = hb_buffer_get_glyph_positions(buf, &count);
    const float scale = desc_.size / face->units_per_em;

    for (unsigned g = 0; g < count;) {
        const uint32_t cluster = info[g].cluster;
        Cluster c;
        c.text_start = cluster;
        c.face = face;
        c.synthetic_italic = synthetic_italic;
        c.glyph_begin = static_cast<uint32_t>(glyphs_.size());

        const uint32_t cp = static_cast<uint32_t>(text_[cluster]);
        for (; g < count && info[g].cluster == cluster; ++g) {
            if (is_invisible(cp)) continue;
            Glyph glyph{info[g].codepoint, pos[g].x_offset, pos[g].y_offset, pos[g].x_advance};
            c.advance += glyph.x_advance * scale;
            glyphs_.push_back(glyph);
        }
        c.glyph_end = static_cast<uint32_t>(glyphs_.size());
        c.text_end = g < count ? info[g].cluster : end;
        c.is_space = cp == ' ' || cp == '\t';
        c.break_after = c.is_space || cp == '-' || cp == 0x2013 || cp == 0x2014;
        clusters_.push_back(c);
    }
    hb_buffer_destroy(buf);
}

void Blend2DTextLayout::break_lines() const {
    lines_.clear();

    // Line metrics come from the requested fonts, not from fallbacks.
    float ascent = 0.0f, height = 0.0f;
    auto include_face = [&](FontFace* f) {
        if (!f) return;
        const BLFontMetrics& m = f->at_size(desc_.size).metrics();
        ascent = std::max(ascent, m.ascent);
        height = std::max(height, m.ascent + m.descent + m.line_gap);
    };
    include_face(fonts_.match(families_[0], desc_.weight, desc_.style == FontStyle::Italic));

    const bool wrap = !desc_.single_line_ellipsis;
    const uint32_t n = static_cast<uint32_t>(clusters_.size());
    uint32_t begin = 0;

    auto emit = [&](uint32_t end) {
        Line line;
        line.begin = begin;
        line.end = end;
        float x = 0.0f;
        for (uint32_t i = begin; i < end; ++i) {
            x += clusters_[i].advance;
            if (!clusters_[i].is_space && !clusters_[i].is_newline) line.width = x;
        }
        line.top = lines_.empty() ? 0.0f : lines_.back().top + lines_.back().height;
        line.height = height * spacing_;
        line.baseline = ascent * baseline_factor_;
        lines_.push_back(line);
        begin = end;
    };

    float x = 0.0f;
    uint32_t last_break = 0; // cluster index after the last break opportunity
    for (uint32_t i = 0; i < n; ++i) {
        const Cluster& c = clusters_[i];
        if (c.is_newline) {
            emit(i + 1);
            x = 0.0f;
            continue;
        }
        if (wrap && !c.is_space && i > begin && x + c.advance > max_width_ + 0.01f) {
            uint32_t at = (last_break > begin) ? last_break : i;
            emit(at);
            x = 0.0f;
            for (uint32_t k = at; k < i; ++k) x += clusters_[k].advance;
        }
        x += c.advance;
        if (c.break_after) last_break = i + 1;
    }
    if (begin < n || lines_.empty() || (n > 0 && clusters_[n - 1].is_newline)) emit(n);
}

void Blend2DTextLayout::apply_ellipsis() const {
    if (lines_.empty()) return;
    Line& line = lines_.front();
    if (lines_.size() == 1 && line.width <= max_width_ + 0.01f) return;
    lines_.resize(1);

    FontFace* face = fonts_.for_codepoint(fonts_.match(families_[0], desc_.weight, false), 0x2026);
    if (!face) return;
    hb_codepoint_t id = 0;
    hb_font_get_nominal_glyph(face->shaper, 0x2026, &id);
    Glyph dots{id, 0, 0, static_cast<int>(hb_font_get_glyph_h_advance(face->shaper, id))};
    const float dots_w = dots.x_advance * desc_.size / face->units_per_em;

    float x = 0.0f;
    uint32_t keep = line.begin;
    while (keep < line.end && !clusters_[keep].is_newline && x + clusters_[keep].advance + dots_w <= max_width_ + 0.01f) {
        x += clusters_[keep].advance;
        ++keep;
    }

    Cluster c;
    c.text_start = c.text_end = keep < clusters_.size() ? clusters_[keep].text_start
                                                        : static_cast<uint32_t>(text_.size());
    c.face = face;
    c.advance = dots_w;
    c.glyph_begin = static_cast<uint32_t>(glyphs_.size());
    glyphs_.push_back(dots);
    c.glyph_end = static_cast<uint32_t>(glyphs_.size());

    clusters_.resize(keep);
    clusters_.push_back(c);
    line.end = keep + 1;
    line.width = x + dots_w;
}

float Blend2DTextLayout::line_x(const Line& line) const {
    return desc_.align == TextAlign::Center ? (max_width_ - line.width) * 0.5f : 0.0f;
}

TextMetrics Blend2DTextLayout::metrics() const {
    ensure_layout();
    TextMetrics m;
    for (const Line& line : lines_) {
        m.width = std::max(m.width, line.width);
        m.height += line.height;
    }
    return m;
}

size_t Blend2DTextLayout::line_count() const {
    ensure_layout();
    return lines_.size();
}

TextHit Blend2DTextLayout::hit_test_point(float x, float y) const {
    ensure_layout();
    TextHit hit;
    for (const Line& line : lines_) {
        if (y < line.top || y >= line.top + line.height) continue;
        float cx = line_x(line);
        if (x < cx) return hit;
        for (uint32_t i = line.begin; i < line.end; ++i) {
            const Cluster& c = clusters_[i];
            if (x < cx + c.advance) {
                hit.inside = true;
                hit.text_position = c.text_start;
                return hit;
            }
            cx += c.advance;
        }
        return hit;
    }
    return hit;
}

void Blend2DTextLayout::paint(BLContext& ctx, PointF origin, Color default_color) const {
    ensure_layout();
    float dy = 0.0f;
    if (desc_.paragraph_align == ParagraphAlign::Center) dy = (max_height_ - metrics().height) * 0.5f;

    std::vector<uint32_t> ids;
    std::vector<BLGlyphPlacement> places;

    for (const Line& line : lines_) {
        const float baseline = origin.y + dy + line.top + line.baseline;
        float x = origin.x + line_x(line);

        for (uint32_t i = line.begin; i < line.end;) {
            const Cluster& first = clusters_[i];
            if (!first.face || first.is_newline) {
                ++i;
                continue;
            }
            const CharStyle* st = first.text_start < styles_.size() ? &styles_[first.text_start] : nullptr;
            const Color color = (st && st->color) ? *st->color : default_color;
            const bool underline = st && st->underline;

            // Gather the following clusters drawn the same way.
            ids.clear();
            places.clear();
            float width = 0.0f;
            uint32_t j = i;
            for (; j < line.end; ++j) {
                const Cluster& c = clusters_[j];
                const CharStyle* s = c.text_start < styles_.size() ? &styles_[c.text_start] : nullptr;
                const Color col = (s && s->color) ? *s->color : default_color;
                if (c.face != first.face || c.synthetic_italic != first.synthetic_italic || c.is_newline ||
                    (s && s->underline) != underline || col.r != color.r || col.g != color.g || col.b != color.b ||
                    col.a != color.a) {
                    break;
                }
                for (uint32_t g = c.glyph_begin; g < c.glyph_end; ++g) {
                    const Glyph& glyph = glyphs_[g];
                    ids.push_back(glyph.id);
                    BLGlyphPlacement p;
                    p.placement = BLPointI(glyph.x_offset, glyph.y_offset);
                    p.advance = BLPointI(glyph.x_advance, 0);
                    places.push_back(p);
                }
                width += c.advance;
            }

            if (!ids.empty()) {
                BLGlyphRun run{};
                run.size = ids.size();
                run.set_glyph_data(ids.data());
                run.set_placement_data(places.data());
                run.placement_type = BL_GLYPH_PLACEMENT_TYPE_ADVANCE_OFFSET;
                const BLFont& font = first.face->at_size(desc_.size);
                if (first.synthetic_italic) {
                    ctx.save();
                    ctx.translate(x, baseline);
                    ctx.apply_transform(BLMatrix2D(1.0, 0.0, -kItalicShear, 1.0, 0.0, 0.0));
                    ctx.fill_glyph_run(BLPoint(0, 0), font, run, to_rgba(color));
                    ctx.restore();
                } else {
                    ctx.fill_glyph_run(BLPoint(x, baseline), font, run, to_rgba(color));
                }
            }
            if (underline) {
                const float thickness = std::max(1.0f, desc_.size / 15.0f);
                ctx.fill_rect(BLRect(x, baseline + desc_.size * 0.1f, width, thickness), to_rgba(color));
            }
            x += width;
            i = j;
        }
    }
}

// ---------------------------------------------------------------------------
// Text system

void Blend2DTextSystem::add_font(const std::vector<uint8_t>& truetype) {
    fonts_.add_memory_font(truetype);
    cache_.clear();
}

TextFormatPtr Blend2DTextSystem::create_format(const TextFormatDesc& desc) {
    auto fmt = std::make_shared<Blend2DTextFormat>();
    fmt->desc = desc;
    fmt->family = encarta::wide_to_utf8(desc.family);
    return fmt;
}

TextLayoutPtr Blend2DTextSystem::create_layout(const std::wstring& text, const TextFormat& format,
                                               float max_width, float max_height) {
    return std::make_shared<Blend2DTextLayout>(fonts_, text, static_cast<const Blend2DTextFormat&>(format),
                                               max_width, max_height);
}

std::shared_ptr<Blend2DTextLayout> Blend2DTextSystem::cached_layout(const std::wstring& text,
                                                                    const Blend2DTextFormat& format,
                                                                    float max_width, float max_height) {
    auto key = std::make_tuple(static_cast<const TextFormat*>(&format), static_cast<int>(max_width * 4.0f),
                               static_cast<int>(max_height * 4.0f), text);
    auto it = cache_.find(key);
    if (it != cache_.end()) return it->second;
    if (cache_.size() > 4000) cache_.clear();
    auto layout = std::make_shared<Blend2DTextLayout>(fonts_, text, format, max_width, max_height);
    cache_.emplace(std::move(key), layout);
    return layout;
}

} // namespace encarta::gfx
