// Tests that need no Encarta disc, so they can run in CI.
#include "audio/smf.h"
#include "core/media_decoders.h"
#include "core/text_codec.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace encarta;

namespace {

int failures = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            std::printf("[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            ++failures;                                                    \
        }                                                                  \
    } while (0)

void put_u16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(x & 0xFF);
    v.push_back(x >> 8);
}
void put_u32(std::vector<uint8_t>& v, uint32_t x) {
    put_u16(v, x & 0xFFFF);
    put_u16(v, x >> 16);
}
void put_tag(std::vector<uint8_t>& v, const char* tag) {
    v.insert(v.end(), tag, tag + 4);
}

std::vector<uint8_t> make_wav(uint16_t tag, uint16_t block_align, uint16_t bits, const std::vector<uint8_t>& data) {
    std::vector<uint8_t> w;
    put_tag(w, "RIFF");
    put_u32(w, static_cast<uint32_t>(4 + 8 + 16 + 8 + data.size()));
    put_tag(w, "WAVE");
    put_tag(w, "fmt ");
    put_u32(w, 16);
    put_u16(w, tag);
    put_u16(w, 1);     // mono
    put_u32(w, 8000);  // sample rate
    put_u32(w, 8000);  // average bytes per second (unused by the decoder)
    put_u16(w, block_align);
    put_u16(w, bits);
    put_tag(w, "data");
    put_u32(w, static_cast<uint32_t>(data.size()));
    w.insert(w.end(), data.begin(), data.end());
    return w;
}

void test_cp1252() {
    CHECK(cp1252_to_wide("") == L"");
    CHECK(cp1252_to_wide("Abc") == L"Abc");
    CHECK(cp1252_to_wide("\x80\x92\x96\x9F") == L"€’–Ÿ");
    CHECK(cp1252_to_wide("\xE9\xFF") == L"éÿ");
    CHECK(cp1252_to_wide("\x81") == std::wstring(1, static_cast<wchar_t>(0x81)));
}

void test_utf8() {
    CHECK(utf8_to_wide("") == L"");
    CHECK(utf8_to_wide("Abc") == L"Abc");
    CHECK(utf8_to_wide("\xC3\xA9\xE2\x80\x94") == L"\u00E9\u2014");
    CHECK(utf8_to_wide("a\xFFz") == L"a\uFFFDz");        // invalid byte
    CHECK(utf8_to_wide("\xE2\x80") == L"\uFFFD");           // truncated sequence
    CHECK(utf8_to_wide("\xC0\xAF") == L"\uFFFD\uFFFD");     // overlong encoding

    std::wstring emoji = utf8_to_wide("\xF0\x9F\x94\x8A"); // U+1F50A
    if (sizeof(wchar_t) == 2) {
        CHECK(emoji == std::wstring({static_cast<wchar_t>(0xD83D), static_cast<wchar_t>(0xDD0A)}));
    } else {
        CHECK(emoji == std::wstring(1, static_cast<wchar_t>(0x1F50A)));
    }
    CHECK(wide_to_utf8(emoji) == "\xF0\x9F\x94\x8A");
    CHECK(wide_to_utf8(L"\u00E9\u2014x") == "\xC3\xA9\xE2\x80\x94x");
}

void test_pcm() {
    DecodedAudio out;
    CHECK(MediaDecoders::decode_wav(make_wav(1, 1, 8, {0x00, 0x80, 0xFF}), out));
    CHECK((out.samples == std::vector<int16_t>{-32768, 0, 32512}));
}

#ifndef _WIN32 // Windows decodes GSM with the system codec, not with project code
void test_gsm() {
    DecodedAudio out;
    std::vector<uint8_t> two_blocks(130, 0);
    CHECK(MediaDecoders::decode_wav(make_wav(0x31, 65, 0, two_blocks), out));
    CHECK(out.sample_rate == 8000);
    CHECK(out.samples.size() == 640); // 320 samples per 65-byte block
    CHECK(!MediaDecoders::decode_wav(make_wav(0x31, 65, 0, std::vector<uint8_t>(10, 0)), out));
}
#endif

void test_smf() {
    // One track: tempo 1 s per quarter, note on, note off one quarter later.
    const uint8_t bytes[] = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
        'M', 'T', 'r', 'k', 0, 0, 0, 19,
        0x00, 0xFF, 0x51, 0x03, 0x0F, 0x42, 0x40,
        0x00, 0x90, 60, 100,
        0x60, 60, 0, // running status
        0x00, 0xFF, 0x2F, 0x00,
    };
    std::vector<uint8_t> smf(bytes, bytes + sizeof(bytes));
    uint16_t tpqn = 0;
    std::vector<MidiEvent> events;
    CHECK(parse_smf(smf, tpqn, events));
    CHECK(tpqn == 96);
    CHECK(events.size() == 3);
    if (events.size() == 3) {
        CHECK(events[0].is_tempo && events[0].tempo_us == 1000000);
        CHECK(events[2].msg == (0x90u | (60u << 8)));
    }
    CHECK(!parse_smf({1, 2, 3}, tpqn, events));
}

} // namespace

int main() {
    test_cp1252();
    test_utf8();
    test_pcm();
#ifndef _WIN32
    test_gsm();
#endif
    test_smf();
    if (failures) return 1;
    std::printf("All unit tests passed.\n");
    return 0;
}
