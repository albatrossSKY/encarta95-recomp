#pragma once

#include "core/iso_fs.h"
#include "core/m12_archive.h"
#include "core/media_decoders.h"
#include "core/ne_resources.h"

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace encarta {

struct MindMazeChoice {
    std::string text;
    uint32_t encarta_ctx_id = 0; // Directly resolves via EncartaDatabase::resolve_context_id()
};

struct MindMazeQuestion {
    uint32_t record_index = 0;
    uint8_t cat_idx = 0;        // 0..8 matching Encarta's 9 categories
    uint8_t difficulty = 0;     // 0..3 (Levels 1..4 in MINDMAZE.IDX)
    uint16_t subcat_idx = 0;    // Subcategory index stored in MINDMAZE.DB
    std::string question;
    MindMazeChoice choices[4];  // choices[0] is always the verified correct answer in MINDMAZE.DB
};

// 1:1 sprite descriptor extracted directly from MM95.EXE DGROUP (DS73 + 0x0F46, 34-byte stride)
struct MindMazeSpriteDef {
    std::string stream_name;    // e.g. "NDOOR.DI$", "JESTER1.DI$", "CARPET1.DI$"
    int16_t x = 0;
    int16_t y = 0;
    uint16_t hit_x1 = 0, hit_y1 = 0, hit_x2 = 0, hit_y2 = 0;
    bool transparent = false;   // flags[0] == 1 -> double-wide color+mask sheet!
    uint16_t flags[6]{};
    uint16_t role_id = 0;       // 0..4 doors, 7..28 characters, 31..39 category wall paintings
};

struct MindMazeCharacterInfo {
    std::string name;
    std::string sprite_stem;    // Prefix matching MM95BAG.M12 sprite (e.g. "JESTER", "ALCHEM")
    std::vector<std::string> dialogues; // Authentic 1995 monologues extracted from MM95.EXE at runtime
};

struct MindMazeAward {
    int rank_index = 0;         // 0..4
    int min_score = 0;
    std::string rank_title;     // "Pupil", "Student", "Honor Student", "Scholar", "Master Scholar Of MindMaze"
    std::string sprite_stream;  // "", "RIBBON.DI$", "MEDAL.DI$", "RING.DI$", "TROPHY.DI$"
};

// Interactive hotspot in a composited 636x301 MindMaze castle chamber
enum class MindMazeHotspotKind {
    DoorNorth,
    DoorSouth,
    DoorEast,
    DoorWest,
    DoorTower,
    Character,
    Painting
};

struct MindMazeRoomHotspot {
    MindMazeHotspotKind kind = MindMazeHotspotKind::DoorNorth;
    int x1 = 0, y1 = 0, x2 = 0, y2 = 0; // In 636x301 room coordinates
    std::string label;
    int param = 0; // Category index (0..8) for Painting, or Character index for Character
};

enum class MindMazeRoomStyle {
    DungeonStone,   // DUNRM.DI$
    PlainStone,     // PLNWALLS.DI$
    ManyDoors,      // RMOFDOOR.DI$
    Grating         // GRATING.DI$
};

struct MindMazeRoom {
    bool exists = false;
    bool visited = false;
    bool revealed = false;      // Illuminated by Striking a Match
    bool is_entrance = false;
    bool is_tower = false;      // Contains DOORTOW.DI$ leading to next floor / Throne Room!
    bool door_n = false;
    bool door_s = false;
    bool door_e = false;
    bool door_w = false;

    MindMazeRoomStyle style = MindMazeRoomStyle::DungeonStone;
    std::string ceiling_sprite;
    std::string floor_sprite;
    std::string prop_sprites[2];
    std::string painting_left;  // PIC1-1..9.DI$
    int painting_left_cat = -1;
    std::string painting_right; // PIC2-1..9.DI$
    int painting_right_cat = -1;
    std::string character_sprite;
    int character_idx = -1;
    int dialogue_idx = 0;
};

enum class MindMazePhase {
    Title,
    Prologue,
    Atrium,
    Exploring,
    Question,
    Victory
};

// Complete native MindMaze castle trivia engine backed by MM95.EXE, MINDMAZE.DB, MINDMAZE.IDX, MM95BAG.M12, and MIDI.
class MindMazeEngine {
public:
    static constexpr int kCategoryCount   = 9;
    static constexpr int kDifficultyCount = 4;
    static constexpr int kBucketCount     = kCategoryCount * kDifficultyCount; // 36
    static constexpr int kRoomWidth       = 636;
    static constexpr int kRoomHeight      = 301;
    static constexpr int kGridSize        = 5;

    bool open(const IsoFilesystem& fs);
    void close();

    bool is_open() const { return open_; }
    size_t question_count() const { return questions_.size(); }
    size_t sprite_def_count() const { return sprite_defs_.size(); }
    size_t dialogue_count() const;

    const std::vector<MindMazeQuestion>& questions() const { return questions_; }
    const std::vector<MindMazeSpriteDef>& sprite_defs() const { return sprite_defs_; }
    const MindMazeSpriteDef* find_sprite_def(const std::string& stream_name) const;
    const std::vector<MindMazeCharacterInfo>& characters() const { return characters_; }
    const std::string& victory_message() const { return victory_message_; }

    // Fetch a random unused question matching category (-1 = All Areas, 0..8 = specific) and difficulty (0..3)
    const MindMazeQuestion* pick_question(int cat_filter, int difficulty, const std::vector<bool>& used_flags, uint32_t& rng_state) const;

    // Decode MM95BAG.M12 KWAJ .DI$ graphics (automatically unpacks double-wide color+mask sheets into clean BGRA!)
    bool load_bag_image(const std::string& stream_name, ImageBGRA& out, bool apply_mask = false, bool restore_2x = false) const;
    // Decode MM95.EXE NE RT_BITMAP resources (#163 iconic 636x437 Dragon & Jester MindMaze banner!)
    bool load_title_banner(ImageBGRA& out, bool restore_2x = true) const;

    // 1:1 Castle Floor Maze Generator (5x5 connected labyrinth with guaranteed path from entrance to Tower Stairs!)
    void generate_floor(int level_1based, uint32_t& rng_state,
                        std::array<MindMazeRoom, kGridSize * kGridSize>& out_grid,
                        int& out_start_x, int& out_start_y,
                        int& out_tower_x, int& out_tower_y) const;

    // 1:1 Castle Chamber Compositor: blends base walls, ceiling, floor, doors, paintings, props & characters
    // at MM95.EXE's exact pixel coordinates using B&W bitmasks, then optionally restores 2x (1272x602)!
    bool compose_room_image(const MindMazeRoom& room, ImageBGRA& out,
                            std::vector<MindMazeRoomHotspot>& out_hotspots,
                            bool restore_2x = true) const;

    // Audio: MM95BAG.M12 WAV sound effects & ENCYC95/MM/MIDI/*.MID authentic castle soundtrack
    bool load_sfx_wav(const std::string& wav_name, std::vector<uint8_t>& out_wav) const;
    bool load_midi_track(const std::string& mid_name, std::vector<uint8_t>& out_mid) const;

    // Helpers
    static const char* category_name(int cat_idx);
    static const char* difficulty_name(int diff_idx);
    static MindMazeAward award_for_score(int score);
    int character_index_for_sprite(const std::string& stream_name) const;

private:
    bool load_questions_and_index(const IsoFilesystem& fs);
    void load_mm95_tables(const IsoFilesystem& fs);
    void blit_masked_sprite(ImageBGRA& canvas, const std::string& stream_name, int dst_x, int dst_y) const;

    const IsoFilesystem* fs_ = nullptr;
    M12Archive bag_m12_;
    NeResourceReader mm95_ne_;
    bool open_ = false;

    std::vector<MindMazeQuestion> questions_;
    std::vector<uint32_t> buckets_[kBucketCount]; // Question indices per (cat_idx * 4 + difficulty)

    std::vector<MindMazeSpriteDef> sprite_defs_;
    std::unordered_map<std::string, size_t> sprite_map_;
    std::vector<MindMazeCharacterInfo> characters_;
    std::string victory_message_;
};

} // namespace encarta
