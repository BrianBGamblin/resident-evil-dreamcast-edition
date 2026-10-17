// Cameo.h - port-added characters: Brian and Kyle, the mansion's landscapers.
// Not part of the original game in any release.
#pragma once

struct Entity;

// Called from room_set once the room's own script has placed its characters and
// before their models load: adds the cameo character for this room, if it has one.
void cameo_room_spawn(void);

// The model file for a cameo character, or NULL for everybody else.
const char* cameo_emd_path(const Entity* em);

// Called every gameplay frame after the room's event scripts: runs a cameo scene.
void cameo_scene_update(void);

// Called after the player's own animation update and before the frame is drawn: poses
// her arm and head when a cameo scene asks for it.
void cameo_after_player(void);

// load_room_bg_image: during a cameo scene each camera's unpacked background is kept, so a
// cut back to it skips the unpack. cached copies it into dst and returns true if kept.
// cam is the camera for a background, CAMEO_BG_MASK + camera for its mask page.
#define CAMEO_BG_MASK 3
bool cameo_bg_cached(int cam, void* dst);
void cameo_bg_keep(int cam, const void* src, int size);

// g_BioCard.cameoProgress bits (saved with the game).
#define CAMEO_BRIAN_MET   0x01   // Brian's scene in the tool shed has played; the player has his note
#define CAMEO_KYLE_SHOOED 0x02   // Kyle has told the player to find her own hiding spot (no note yet)
#define CAMEO_KYLE_MET    0x04   // Kyle has his brother's note and has gone to find him

// The note Brian hands over: the unused PICK AXE id (no release hands it out), with its
// own image type (icon row 0x4C appended to item_all.pix, viewer model item_m2/IC0V.IVM)
// and a FILE entry (file index 16: item_m2/filem_c0.pix, collected flag 0x82 + 16).
#define CAMEO_ITEM_NOTE    0x4C
#define CAMEO_NOTE_IMAGE   0x4D
#define CAMEO_FILE_NOTE    16

void cameo_apply_item_tables(void);                       // after the item tables are installed
const unsigned char* cameo_item_name(unsigned char itemId);          // NULL = not ours
unsigned char* cameo_item_description(unsigned short descIndex);    // NULL = not ours
