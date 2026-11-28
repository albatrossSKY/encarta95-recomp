// Disc-free tests for the Blend2D text layout (Linux and macOS).
#include "gfx/blend2d/text_engine.h"

#include <cstdio>
#include <string>

using namespace encarta::gfx;

namespace {

int failures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::printf("[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

std::shared_ptr<Blend2DTextLayout> make(Blend2DTextSystem& sys, const TextFormat& fmt, const std::wstring& text,
                                        float width) {
    return std::static_pointer_cast<Blend2DTextLayout>(sys.create_layout(text, fmt, width, 1000.0f));
}

} // namespace

int main(int argc, char** argv) {
    Blend2DTextSystem sys;
    if (argc < 2 || !sys.init(argv[1])) {
        std::printf("usage: %s <font dir>\n", argv[0]);
        return 2;
    }
    auto fmt = sys.create_format({L"Segoe UI", 15.0f});

    // One line, then wrapping at spaces when narrower
    auto wide = make(sys, *fmt, L"alpha beta gamma", 1000.0f);
    const TextMetrics one = wide->metrics();
    CHECK(wide->line_count() == 1);
    CHECK(one.width > 50.0f && one.width < 200.0f);
    CHECK(one.height > 15.0f && one.height < 30.0f);
    auto narrow = make(sys, *fmt, L"alpha beta gamma", one.width * 0.5f);
    CHECK(narrow->line_count() >= 2);
    CHECK(narrow->metrics().width <= one.width * 0.5f + 0.5f);

    // Trailing spaces do not count towards the width
    CHECK(make(sys, *fmt, L"alpha beta gamma    ", 1000.0f)->metrics().width == one.width);

    // A word longer than the line is split rather than overflowing
    auto split = make(sys, *fmt, L"abcdefghijklmnopqrstuvwxyz", 40.0f);
    CHECK(split->line_count() > 1);
    CHECK(split->metrics().width <= 40.5f);

    // Explicit newlines
    CHECK(make(sys, *fmt, L"a\nb\nc", 1000.0f)->line_count() == 3);
    CHECK(make(sys, *fmt, L"", 100.0f)->metrics().height > 0.0f);

    // Proportional line spacing
    auto spaced = make(sys, *fmt, L"alpha", 1000.0f);
    spaced->set_line_spacing(1.5f, 1.1f);
    CHECK(spaced->metrics().height > one.height * 1.45f);

    // Bold text is wider
    auto bold = make(sys, *fmt, L"alpha beta gamma", 1000.0f);
    bold->set_font_weight(FontWeight::Bold, {0, 16});
    CHECK(bold->metrics().width > one.width);

    // Hit testing returns the character under the point
    const std::wstring text = L"iiii WWWW";
    auto hit = make(sys, *fmt, text, 1000.0f);
    const float mid = hit->metrics().height * 0.5f;
    CHECK(hit->hit_test_point(1.0f, mid).inside);
    CHECK(hit->hit_test_point(1.0f, mid).text_position == 0);
    CHECK(hit->hit_test_point(hit->metrics().width - 1.0f, mid).text_position == text.size() - 1);
    CHECK(!hit->hit_test_point(hit->metrics().width + 5.0f, mid).inside);
    CHECK(!hit->hit_test_point(1.0f, 500.0f).inside);
    // ...including on a wrapped second line
    auto two = make(sys, *fmt, L"aaaa bbbb", 45.0f);
    CHECK(two->line_count() == 2);
    CHECK(two->hit_test_point(1.0f, two->metrics().height * 0.75f).text_position == 5);

    // Single-line formats trim with an ellipsis instead of wrapping
    TextFormatDesc desc{L"Segoe UI", 15.0f};
    desc.single_line_ellipsis = true;
    auto trim = sys.create_format(desc);
    auto cut = make(sys, *trim, L"alpha beta gamma delta epsilon", 80.0f);
    CHECK(cut->line_count() == 1);
    CHECK(cut->metrics().width <= 80.5f);
    CHECK(cut->metrics().width > 60.0f);

    // Symbols and emoji the UI uses come from fallback fonts with real advances
    for (const wchar_t* s : {L"→", L"▶", L"\U0001F50A", L"\U0001F4D6", L"ə"}) {
        CHECK(make(sys, *fmt, s, 1000.0f)->metrics().width > 3.0f);
    }

    if (failures) return 1;
    std::printf("All text layout tests passed.\n");
    return 0;
}
