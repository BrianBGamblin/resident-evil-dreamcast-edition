// Cameo.cpp - port-added characters: Brian and Kyle, the mansion's landscapers.
//
// Neither is in any release of the game. Each is a model of his own on Barry's
// skeleton (id 34), placed the way a room script places a character: one
// enemy_set record handed to cmd_enemy_set, so everything downstream (model
// load, joints, shadow, collision) is the game's own path. Only the model file
// differs, and LoadEntityEMD asks cameo_emd_path for it.
//
// Brian's scene drives him the way the event scripts drive a character: state 8
// with behaviour 1 plays one of his gestures (cameo/tools/make_scene.py writes them
// into brian_scene.emd), behaviour 2 walks him to a point. The cues run on the
// clock from the start of his recorded line, so they stay on the words.
#include "../../Globals.h"
#include "../../DebugPrint.h"
#include "../Entities.h"
#include "../entities/EntityCommon.h"
#include "../../platform/platform.h"
#include "Cameo.h"
#include "../PrintText.h"      // STR()
#include "../../marni/MarniSound.h"
#include "../../system/AssetPath.h"
#ifdef RE1_DREAMCAST
#include "../../platform/dreamcast/dc_settings.h"   // g_dcSet.brothers
#endif
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cstdlib>

extern int cmd_enemy_set(void);
extern unsigned char g_ItemImageLookupTable[459];
extern void LoadHeldItemsImages(void);   // GameStart.cpp: the pockets' pictures
extern void dc_voice_play_file(const char* name);
#ifdef RE1_DREAMCAST
extern void dc_audio_mark_music(int bank);
#endif
extern void Flg_on(int baseAddr, unsigned int bitIndex);      // CmdFunctions.cpp
extern void FUN_00473f10(int* baseAddr, unsigned int bitIndex); // CmdFunctions.cpp: clears the bit

struct CameoSpot {
    unsigned char stage;      // base stage row (get_stage_id)
    unsigned char room;
    const char*   emd;
    short         x, y, z;
    unsigned short angle;     // 4096 to the turn
    unsigned char skipIf;     // cameoProgress bit that keeps him away
};

#define CAMEO_SHED_STAGE 0
#define CAMEO_SHED_ROOM  0x1B
#define CAMEO_GUARD_STAGE 3
#define CAMEO_GUARD_ROOM  0x03

static const CameoSpot s_spots[] = {
    // Brian: the tool shed between the mansion and the courtyard, until he has met the player.
    { CAMEO_SHED_STAGE, CAMEO_SHED_ROOM, "enemy/brian_sc.emd", 2700, 0, 4200, 0x800, CAMEO_BRIAN_MET },
    // Kyle: the guardhouse save room, sitting on the bed, until he has his brother's note.
    { CAMEO_GUARD_STAGE, CAMEO_GUARD_ROOM, "enemy/kyle_sc.emd", 7600, 0, 3200, 0xC00, CAMEO_KYLE_MET },
};

#define CAMEO_SLOTS 16
static const char* s_slotEmd[CAMEO_SLOTS];
static int s_brianSlot = -1;
static int s_kyleSlot = -1;
static void kyle_spawned(void);
static bool player_has_note(void);

// ---- kept backgrounds (cameo_bg_cached / cameo_bg_keep, Room.cpp) ----------------------
#define BG_KEEP_CAMS (CAMEO_BG_MASK * 2)   // three cameras' backgrounds, then their mask pages
static bool s_bgKeepOn;
static void* s_bgKeep[BG_KEEP_CAMS];
static int s_bgKeepSize[BG_KEEP_CAMS];

static void bg_keep_off(void)
{
    for (int i = 0; i < BG_KEEP_CAMS; i++) {
        free(s_bgKeep[i]);
        s_bgKeep[i] = NULL;
        s_bgKeepSize[i] = 0;
    }
    s_bgKeepOn = false;
}

bool cameo_bg_cached(int cam, void* dst)
{
    if (!s_bgKeepOn || cam < 0 || cam >= BG_KEEP_CAMS || s_bgKeep[cam] == NULL) return false;
    memcpy(dst, s_bgKeep[cam], (size_t)s_bgKeepSize[cam]);
    return true;
}

void cameo_bg_keep(int cam, const void* src, int size)
{
    if (!s_bgKeepOn || cam < 0 || cam >= BG_KEEP_CAMS || s_bgKeep[cam] != NULL || size <= 0) return;
    s_bgKeep[cam] = malloc((size_t)size);
    if (s_bgKeep[cam] == NULL) return;            // short of memory: it just unpacks every time
    memcpy(s_bgKeep[cam], src, (size_t)size);
    s_bgKeepSize[cam] = size;
}

const char* cameo_emd_path(const Entity* em)
{
    int slot = (int)(em - g_EnemiesList);
    if (slot < 0 || slot >= CAMEO_SLOTS) return NULL;
    return s_slotEmd[slot];
}

static int s_sceneStep;          // 0 = waiting to start, -1 = no scene in this room
static unsigned int s_sceneStart;

// ----------------------------------------------------------------------------
// Brian's music: BGM_56 (Brian's pick, "Long Lost Friend") under his scene, looping
// until the player leaves the room. The shed has no music of its own, so nothing is
// cut to make room for it. Levels are DirectSound hundredths of a dB, eased a step a
// frame: well under his voice while he talks, a little fuller once he has gone.
// ----------------------------------------------------------------------------
#define MUSIC_SILENT   -3000
#define MUSIC_UNDER    -1150
#define MUSIC_AFTER     -550
#define MUSIC_STEP        40

static int s_musicBank;
static int s_musicVol;
static int s_musicTarget;

// Kyle's scene crosses from the save room's own music into BGM_56 instead: the room's
// banks sink and the new track rises on the clock, on matched curves (equal power), so
// the two overlap and neither leaves a hole. Brian 10/16: "blend the save theme into
// the brian music theme a bit better" (the room's music used to cut off in 0.4 s).
static unsigned int s_musicRiseStart, s_musicRiseMs;
static bool s_roomFading;
static unsigned int s_roomFadeStart, s_roomFadeMs;

static int level_of_gain(int full, float g)
{
    if (g <= 0.0001f) return -4000;
    const int v = full + (int)(2000.0f * log10f(g));
    return v < -4000 ? -4000 : v;
}

// Opening the track is a disc read the game waits for: done in the middle of Kyle's scene
// it stuttered the picture and the voice (Brian 10/16). His scene opens it during the
// door into the room (music_preload, silent and not started) and only starts it later.
static bool s_musicPreloaded;

static void music_open(void)
{
    char path[260];
    sprintf(path, "%s", GAME_DATA_ROOT "sound\\bgm_56.wav");
    findAndOpenFile(path);
    s_musicBank = loadSndBankFromWav(path);
    if (s_musicBank == 0) return;
#ifdef RE1_DREAMCAST
    dc_audio_mark_music(s_musicBank);
#endif
    pan_set(s_musicBank, 0);
    set_volume(s_musicBank, -10000);
}

static void music_preload(void)
{
    if (s_musicBank != 0) return;
    music_open();
    s_musicPreloaded = s_musicBank != 0;
}

static void music_start(void)
{
    if (s_musicBank != 0 && !s_musicPreloaded) return;
    if (s_musicBank == 0) music_open();
    if (s_musicBank == 0) return;
    s_musicPreloaded = false;
    s_musicVol = MUSIC_SILENT;
    s_musicTarget = MUSIC_UNDER;
    pan_set(s_musicBank, 0);
    set_volume(s_musicBank, s_musicVol);
    SetSndSlot(s_musicBank, 1);          // 1 = loop the whole track, as g_BgmLoopTable does
}

static void music_stop(void)
{
    s_roomFading = false;
    s_musicPreloaded = false;
    s_musicRiseMs = 0;
    if (s_musicBank == 0) return;
    destroySndBank(s_musicBank);         // the Dreamcast backend fades a music bank out first
    s_musicBank = 0;
}

static void music_update(void)
{
    const unsigned int now = plat_time_ms();
    if (s_roomFading) {
        const float t = s_roomFadeMs == 0 ? 1.0f : (float)(now - s_roomFadeStart) / (float)s_roomFadeMs;
        const int v = t >= 1.0f ? -10000 : level_of_gain(g_bgmDefaultVolume, cosf(t * 1.5707963f));
        for (int i = 0; i < 3; i++) {
            if (g_SndBank[i].handle != 0) set_volume(g_SndBank[i].handle, v);
        }
    }
    if (s_musicPreloaded) return;           // opened, waiting for its cue
    if (s_musicBank != 0 && s_musicRiseMs != 0) {
        const float t = (float)(now - s_musicRiseStart) / (float)s_musicRiseMs;
        if (t >= 1.0f) {
            s_musicVol = s_musicTarget;
            s_musicRiseMs = 0;
        } else {
            s_musicVol = level_of_gain(s_musicTarget, sinf(t * 1.5707963f));
        }
        set_volume(s_musicBank, s_musicVol);
        return;
    }
    if (s_musicBank == 0 || s_musicVol == s_musicTarget) return;
    if (s_musicVol < s_musicTarget) {
        s_musicVol = (s_musicVol + MUSIC_STEP > s_musicTarget) ? s_musicTarget : s_musicVol + MUSIC_STEP;
    } else {
        s_musicVol = (s_musicVol - MUSIC_STEP < s_musicTarget) ? s_musicTarget : s_musicVol - MUSIC_STEP;
    }
    set_volume(s_musicBank, s_musicVol);
}

void cameo_room_spawn(void)
{
    music_stop();                        // a new room: the player has left the shed
    bg_keep_off();
    memset(s_slotEmd, 0, sizeof(s_slotEmd));
    s_brianSlot = -1;
    s_kyleSlot = -1;
    s_sceneStep = -1;
    if ((g_main_state_flags2 & MSF2_ATTRACT_DEMO) != 0) return;
#ifdef RE1_DREAMCAST
    // the LOST BROTHERS SCENARIO (Dreamcast Options, off by default): without it the game
    // is the original; switched on or off it takes effect at the next room
    if (g_dcSet.brothers == 0) return;
#endif

    const CameoSpot* spot = NULL;
    for (unsigned int i = 0; i < sizeof(s_spots) / sizeof(s_spots[0]); i++) {
        if (s_spots[i].stage == get_stage_id() && s_spots[i].room == g_roomId &&
            (g_CameoProgress & s_spots[i].skipIf) == 0) {
            spot = &s_spots[i];
            break;
        }
    }
    if (spot == NULL) return;

    // The room loader walks the list from slot 0 and stops after g_enemy_count
    // live entries, so the cameo takes the first slot the room left empty.
    int slot = -1;
    for (int i = 0; i < CAMEO_SLOTS; i++) {
        if ((g_EnemiesList[i].status_flags & 1) == 0) { slot = i; break; }
    }
    if (slot < 0) return;

    // The record a room script uses for a standing Barry (ROOM1061), with our
    // place and facing: id 34, empty hands, no kill flag, always placed.
    unsigned char rec[0x16];
    memset(rec, 0, sizeof(rec));
    rec[0] = 0x1B;
    rec[1] = 0x22;
    rec[2] = 0x00;
    rec[3] = 0xFF;
    rec[4] = 0x01;
    rec[5] = 0x02;
    rec[8]  = (unsigned char)(spot->angle & 0xFF);
    rec[9]  = (unsigned char)(spot->angle >> 8);
    rec[12] = (unsigned char)(spot->x & 0xFF);
    rec[13] = (unsigned char)((unsigned short)spot->x >> 8);
    rec[14] = (unsigned char)(spot->y & 0xFF);
    rec[15] = (unsigned char)((unsigned short)spot->y >> 8);
    rec[16] = (unsigned char)(spot->z & 0xFF);
    rec[17] = (unsigned char)((unsigned short)spot->z >> 8);
    rec[0x12] = (unsigned char)slot;

    unsigned char* savedOps = g_ScdOpcodes;
    Entity* savedEntity = ENTITY;
    g_ScdOpcodes = rec;
    cmd_enemy_set();
    g_ScdOpcodes = savedOps;
    ENTITY = savedEntity;

    s_slotEmd[slot] = spot->emd;
    if (spot->stage == CAMEO_SHED_STAGE && spot->room == CAMEO_SHED_ROOM) {
        s_brianSlot = slot;
        s_sceneStep = 0;
    }
    if (spot->stage == CAMEO_GUARD_STAGE && spot->room == CAMEO_GUARD_ROOM) {
        s_kyleSlot = slot;
        kyle_spawned();
        if (player_has_note()) music_preload();     // his scene will want it: open it behind the door
        // his scene will cut between the cameras (not when he only sits: shooed, no note)
        s_bgKeepOn = player_has_note() || (g_CameoProgress & CAMEO_KYLE_SHOOED) == 0;
    }
    dbg_printf("[cameo] stage %u room %02X: %s in slot %d\n",
               (unsigned int)get_stage_id(), (unsigned int)g_roomId, spot->emd, slot);
}

// ----------------------------------------------------------------------------
// The CARETAKER'S NOTE
// ----------------------------------------------------------------------------

static constexpr auto s_noteName = STR("CARETAKER'S NOTE\x07");
// Brian's words; spelling and punctuation only. STR's escapes are doubled
// (ItemDescriptions.cpp): \\n a new line, \\p the next page.
static constexpr auto s_noteText = STR("Kyle, if you read this,\\nI'll be in the main hall.\\p "
                                       "I just hope you're\\nall right.\\n                - Brian");

const unsigned char* cameo_item_name(unsigned char itemId)
{
    return itemId == CAMEO_ITEM_NOTE ? s_noteName.bytes : NULL;
}

unsigned char* cameo_item_description(unsigned short descIndex)
{
    return descIndex == CAMEO_ITEM_NOTE - 1 ? (unsigned char*)s_noteText.bytes : NULL;
}

// The note's record copies the MUSIC NOTES' (a key item, one held, name always known)
// with its own image type. Its stack limit is the byte before its record - the
// max-quantity table overlaps the lookup by one byte (dc_apply_item_tables).
void cameo_apply_item_tables(void)
{
    unsigned char* rec = &g_ItemImageLookupTable[CAMEO_ITEM_NOTE * 4];
    rec[0] = CAMEO_NOTE_IMAGE;
    rec[1] = 0x80;
    rec[2] = 0x80;
    rec[-1] = 1;
    g_ItemMaxQty[CAMEO_ITEM_NOTE * 4] = 1;
}

// Into the first empty pocket; with none free it goes to the item box, as anything
// left over would.
static int pocket_count(void)
{
    return ((g_playerEntity.id & 3) == CHAR_JILL) ? 8 : 6;
}

static bool s_itemsDirty;        // Kyle's scene changed the pockets; their pictures reload when it ends

static bool give_item(unsigned char id, unsigned char qty, bool later = false)
{
    ItemSlot* pockets = (ItemSlot*)g_ItemSlotsPointer;
    bool placed = false;
    for (int i = 0; i < pocket_count() && !placed; i++) {
        if (pockets[i].Id == 0) {
            pockets[i].Id = id;
            pockets[i].qty = qty;
            placed = true;
        }
    }
    if (placed) {
        if (later) s_itemsDirty = true;
        else LoadHeldItemsImages();      // a pocket shows the picture loaded for it
    }
    for (int i = 0; i < 48 && !placed; i++) {
        if (g_itemboxSlots[i].Id == 0) {
            g_itemboxSlots[i].Id = id;
            g_itemboxSlots[i].qty = qty;
            placed = true;
        }
    }
    return placed;
}

static void cameo_give_note(void)
{
    const bool placed = give_item(CAMEO_ITEM_NOTE, 1);
    Flg_on((int)g_RoomFlags, ROOM_FLAG_FILE_BASE + CAMEO_FILE_NOTE);
    dbg_printf("[cameo] the note: %s\n", placed ? "given" : "no room anywhere");
}

// ----------------------------------------------------------------------------
// Brian's scene in the tool shed
// ----------------------------------------------------------------------------

// What a cue does to him.
enum { CUE_MUSIC, CUE_VOICE, CUE_GESTURE, CUE_TURN, CUE_NOTE, CUE_WALK, CUE_GONE };

struct Cue {
    unsigned int ms;          // from the start of the scene
    unsigned char what;
    unsigned char anim;       // CUE_GESTURE: the animation in brian_scene.emd
};

// The line (cameo/voice/brian_shed.wav) starts at 300 ms; the words are at
//   0.4 "Who, who are you?"   2.9 "Ah, never mind."   5.3 "My name is Brian..."
//   8.4 "I'm looking for my brother..."   14.8 "I was gonna leave this note here,
//   but do you think you could take it?"   20.1 "If you run into him..."
//   24.4 "I gotta find him."   25.6 "All the best to you."   27.0 end
static const Cue s_cues[] = {
    {     0, CUE_MUSIC,   0 },     // "Long Lost Friend" eases in under him
    {   300, CUE_VOICE,   0 },
    {   400, CUE_GESTURE, 2 },     // startled: a look over the shoulder
    {  1500, CUE_GESTURE, 3 },     // ...and he turns round to face the player
    {  1500, CUE_TURN,    0 },
    {  3000, CUE_GESTURE, 4 },     // never mind: a wave of the hand
    {  5500, CUE_GESTURE, 5 },     // my name is Brian: hand to the chest
    {  8600, CUE_GESTURE, 47 },    // my brother... we lost each other
    { 16300, CUE_GESTURE, 48 },    // the note: from the bib pocket, held out
    { 19600, CUE_NOTE,    0 },     // she takes it
    { 19800, CUE_GESTURE, 50 },    // ...he nods
    { 24500, CUE_GESTURE, 52 },    // a look to the far doors, then all the best
    { 27300, CUE_WALK,    0 },     // out through the courtyard doors
    { 33300, CUE_GONE,    0 },     // in case the walk never arrives
};

#define BRIAN_EXIT_X 9500        // the courtyard doors (door 1 zone, x 8800-10500 z 4300-7500)
#define BRIAN_EXIT_Z 5900
#define BRIAN_DONE_FLAG 0x3F     // g_SysFlags bit the walk raises on arrival (the scripts' scratch bit)

static bool s_turning;
static bool s_walking;

static void brian_gesture(Entity* b, unsigned char anim)
{
    b->state = 8;
    b->ignore_player_flag = 0;
    b->action_behavior = 1;
    b->action_state = 0;
    b->animationId = anim;
    b->scd_anim_param = BRIAN_DONE_FLAG;
    b->scd_entity_flags = 0;
    b->scd_timer = 0;
}

static void brian_walk(Entity* b)
{
    FUN_00473f10((int*)g_SysFlags, BRIAN_DONE_FLAG);
    b->state = 8;
    b->ignore_player_flag = 0;
    b->action_behavior = 2;
    b->action_state = 0;
    b->collisionFlags &= 0x7F;
    b->unk_c6 = BRIAN_EXIT_X;
    b->unk_c8 = BRIAN_EXIT_Z;
    b->scd_anim_param = BRIAN_DONE_FLAG;
    b->scd_timer = 0x60;
    b->scd_entity_flags = 0;
}

// Turn `e` toward (x, z) by at most `step`; returns true once it faces it.
static bool face_toward(Entity* e, int x, int z, short step)
{
    VECTOR target;
    target.x = x;
    target.y = 0;
    target.z = z;
    Entity* saved = ENTITY;
    ENTITY = e;
    int d = turn_toward_target(&target, step);
    e->angle = (short)((e->angle + d) & 0xFFF);
    ENTITY = saved;
    return d == 0;
}

static void scene_end(Entity* b)
{
    if (b != NULL) {
        // Gone through the courtyard doors. He stays a live entry in the room's list:
        // clearing his status bit mid-room left the player spinning on the spot with
        // blood and stuttering sound until the next room. So: standing idle (id 34 idles
        // with no code), every joint undrawn, no shadow, parked inside the wall past
        // the doors where nobody can walk into him.
        b->state = 1;
        b->ignore_player_flag = 0;
        b->action_behavior = 0;
        b->action_state = 0;
        b->scd_entity_flags |= 0x40;
        for (int j = 0; j < b->jointCount; j++) {
            b->jointsStructs[j].flags = 0;
        }
        b->scaMatrixData.localMatrix.t[0] = 11000;
        b->scaMatrixData.localMatrix.t[2] = BRIAN_EXIT_Z;
        b->position.x = 11000;
        b->position.z = BRIAN_EXIT_Z;
    }
    g_CameoProgress |= CAMEO_BRIAN_MET;
    s_sceneStep = -1;
    dbg_printf("[cameo] Brian's scene over\n");
}


static void brian_update(void)
{
    if (s_sceneStep < 0 || s_brianSlot < 0) return;
    Entity* b = &g_EnemiesList[s_brianSlot];
    PlayerEntity* p = &g_playerEntity;
    const int px = p->scaMatrixData.localMatrix.t[0];
    const int pz = p->scaMatrixData.localMatrix.t[2];
    const int bx = b->scaMatrixData.localMatrix.t[0];
    const int bz = b->scaMatrixData.localMatrix.t[2];

    if (s_sceneStep == 0) {
        // Starts once the door has finished and the room is on screen.
        if ((g_main_state_flags & (MSF_DOOR_TRANSITION | MSF_ROOM_TRANSITION | MSF_FADE_ACTIVE |
                                   MSF_MENU_PENDING | MSF_MENU_ACTIVE)) != 0) return;
        if ((b->status_flags & 1) == 0) return;
        // He is busy at the shelf with his back to the door she came in by.
        face_toward(b, px, pz, 0x800);
        b->angle = (short)((b->angle + 0x800) & 0xFFF);
        s_sceneStart = plat_time_ms();
        s_sceneStep = 1;
        s_turning = false;
        s_walking = false;
        dbg_printf("[cameo] Brian's scene starts\n");
    }

    // The player stands and listens: a blank pad (game_loop also opens the menu from it).
    // g_message_flags is left alone: putting its bits back by hand once left the player
    // in a behaviour with no handler (a turn on the spot that never ended).
    g_PlayerDpadHeld = 0;
    g_PlayerDpadPressed = 0;
    g_PlayerPadHeld = 0;
    // She turns to him while he is still at the shelf, then stays put (turning her
    // later, as he walks out behind her, spun her on the spot).
    const unsigned int now = plat_time_ms() - s_sceneStart;
    if (now < 1500) {
        PlayerEntity* saved = (PlayerEntity*)ENTITY;
        VECTOR target;
        target.x = bx;
        target.y = 0;
        target.z = bz;
        ENTITY = (Entity*)p;
        int d = turn_toward_target(&target, 0x40);
        p->directionAngle = (short)((p->directionAngle + d) & 0xFFF);
        ENTITY = (Entity*)saved;
    }

    while (s_sceneStep - 1 < (int)(sizeof(s_cues) / sizeof(s_cues[0])) &&
           now >= s_cues[s_sceneStep - 1].ms) {
        const Cue& c = s_cues[s_sceneStep - 1];
        s_sceneStep++;
        switch (c.what) {
        case CUE_VOICE:   dc_voice_play_file("brian01"); break;
        case CUE_MUSIC:   music_start(); break;
        case CUE_GESTURE: brian_gesture(b, c.anim); break;
        case CUE_TURN:    s_turning = true; break;
        case CUE_NOTE:    cameo_give_note(); break;
        case CUE_WALK:    brian_walk(b); s_walking = true; s_musicTarget = MUSIC_AFTER; break;
        case CUE_GONE:    scene_end(b); return;
        }
    }

    if (s_turning && face_toward(b, px, pz, 0x60)) {
        s_turning = false;
    }
    if (s_walking && Flg_ck((int)g_SysFlags, BRIAN_DONE_FLAG) != 0) {
        scene_end(b);
    }
}

// ----------------------------------------------------------------------------
// Kyle's scene in the guardhouse save room
//
// He sits on the bed. On the way in the player walks a few steps into the room and he
// jumps up: "Hey, back off!" (his recorded line, cameo/voice/kyle01.wav). With
// Brian's note in her pockets she holds it out and the second half plays (kyle02.wav):
// he reads it, asks after his brother, says sorry, gives her a green herb and leaves
// by the door. Without the note he tells her to find her own hiding spot and sits down
// again; the next time she comes in with it he gets up and the second half plays.
//
// Shots cut between the room's two cameras (camera 1 sees his face over her shoulder,
// camera 0 hers over his) with the renderer's zoom for the close-ups (Dreamcast only).
// The player is moved by the pad (a held "forward") and her left arm and head by
// joint rotations of our own: bit 0x10 on a joint makes Joint_move leave it alone.
// ----------------------------------------------------------------------------
#ifdef RE1_DREAMCAST
extern void dc_view_zoom(float zoom, float fx, float fy);   // MarniDX_PVR.cpp
#endif

enum {
    KA_SIT = 60, KA_STAND_UP, KA_BACK_OFF, KA_POINT, KA_ARMS_CROSS, KA_LOOK_NOTE, KA_TAKE_NOTE,
    KA_READ, KA_FROM_BROTHER, KA_PLEAD, KA_SORRY, KA_NIGHTMARE, KA_MY_HEAD, KA_MY_NAME,
    KA_THANKS, KA_ACCORDING, KA_POCKET, KA_CAREFUL, KA_HERB, KA_GOODBYE, KA_SIT_DOWN, KA_STAND_SLOW,
};
#define KYLE_NOTE_JOINT 15       // cameo/tools/make_kyle_scene.py: the note in his right hand
#define KYLE_HERB_JOINT 16       // ...and the green herb

#define KYLE_SEAT_X   7600
#define KYLE_SEAT_Z   3200       // hips on the edge of the mattress (the bed box ends at z 3564)
#define KYLE_RISE_Z   3850       // where he stands up to: clear of the bed
#define KYLE_SEAT_ANGLE 0xC00
#define KYLE_MARK_X   7020       // where he stands to talk to her (cameo/tools/blocking.py)
#define KYLE_MARK_Z   5570
#define PLAYER_MARK_X 7400
#define PLAYER_MARK_Z 6600
#define KYLE_DONE_FLAG 0x3F      // g_SysFlags bit his walks raise on arrival (as Brian's)

enum {
    KC_VOICE, KC_GEST, KC_GEST_LOOP, KC_WALK, KC_FACE, KC_TURN, KC_SIT_SLIDE, KC_RISE_SLIDE, KC_PROP,
    KC_CAM, KC_ZOOM, KC_FOCUS, KC_PWALK, KC_PFACE, KC_PARM, KC_PNOD,
    KC_TAKE_NOTE, KC_GIVE_HERB, KC_ROOM_FADE, KC_MUSIC, KC_MUSIC_AFTER,
    KC_WAIT_PLAYER, KC_WAIT_KYLE, KC_NEXT, KC_END,
};
enum { SEC_ENTER, SEC_A, SEC_SHOO, SEC_RETURN, SEC_B, SEC_EXIT, SEC_COUNT };
enum { FOCUS_KYLE, FOCUS_PLAYER, FOCUS_BOTH };
#define NEXT_AFTER_ENTER  -1      // KC_NEXT targets the scene decides at its start
#define NEXT_AFTER_A      -2

struct KCue {
    unsigned short ms;           // from the start of the section
    unsigned char  what;
    short          a, b;
};

static const KCue s_kEnter[] = {
    {    0, KC_CAM, 0, 100 }, { 0, KC_FOCUS, FOCUS_BOTH, 0 },
    {    0, KC_PWALK, PLAYER_MARK_X, PLAYER_MARK_Z },
    {    0, KC_WAIT_PLAYER, 0, 0 },
    {    0, KC_PFACE, 1, 0 },
    {  300, KC_NEXT, NEXT_AFTER_ENTER, 0 },
};

// kyle01: 0.15 "Hey, back off!"  2.19 "What are you doing in here?"  3.61 "Get out and find
// your own hiding spot."  5.71 "This room isn't big enough for the both of us."  7.5 end
static const KCue s_kA[] = {
    {  300, KC_VOICE, 1, 0 },
    {  350, KC_GEST, KA_STAND_UP, 0 }, { 350, KC_RISE_SLIDE, 500, 0 },
    {  750, KC_FACE, 1, 0 },
    { 1100, KC_CAM, 1, 100 }, { 1100, KC_FOCUS, FOCUS_BOTH, 0 },
    { 1400, KC_GEST, KA_BACK_OFF, 0 },
    { 2450, KC_WALK, KYLE_MARK_X, KYLE_MARK_Z },
    { 3850, KC_GEST, KA_POINT, 0 },
    { 3850, KC_ZOOM, 140, 500 },
    { 5950, KC_GEST, KA_ARMS_CROSS, 0 },
    { 8000, KC_NEXT, NEXT_AFTER_A, 0 },
};

// No note: he goes back to the bed and sits down again.
static const KCue s_kShoo[] = {
    {    0, KC_ZOOM, 100, 700 },
    {  500, KC_FACE, 0, 0 },
    {  500, KC_WALK, KYLE_SEAT_X, KYLE_RISE_Z },
    {  500, KC_WAIT_KYLE, 0, 0 },
    {  550, KC_TURN, KYLE_SEAT_ANGLE, 0 },
    { 1100, KC_GEST, KA_SIT_DOWN, 0 }, { 1100, KC_SIT_SLIDE, 900, 0 },
    { 2200, KC_GEST_LOOP, KA_SIT, 0 },
    { 2300, KC_END, CAMEO_KYLE_SHOOED, 0 },
};

// She is back with the note: he gets up and comes over without a word.
static const KCue s_kReturn[] = {
    {    0, KC_GEST, KA_STAND_SLOW, 0 }, { 0, KC_RISE_SLIDE, 1100, 0 },
    {  700, KC_FACE, 1, 0 },
    { 1200, KC_WALK, KYLE_MARK_X, KYLE_MARK_Z },
    { 1200, KC_WAIT_KYLE, 0, 0 },
    { 1300, KC_FACE, 1, 0 },
    { 1600, KC_NEXT, SEC_B, 0 },
};

// kyle02 (from 0.6 s here): 0.27 "What's this? A note?"  3.53 "Wait, this handwriting."
// 5.71 "It's from my brother."  7.45 "Where did you get this? Is he still alive?"
// 12.37 "Ah, I'm sorry. I shouldn't have yelled at you like that."  15.87 "It's just,
// this place is a total nightmare."  17.93 "My head is all over the place."  20.35 "My
// name is Kyle."  21.43 "Thank you for bringing this to me."  23.29 "According to this
// note, my brother made it to the main hall."  25.89 "I have to go find him before it's
// too late."  28.69 "You should be careful out there. There are things everywhere."
// 32.71 "Good luck."  33.53 "Goodbye."
static const KCue s_kB[] = {
    {     0, KC_PARM, 1, 0 },
    {     0, KC_ZOOM, 150, 600 }, { 0, KC_FOCUS, FOCUS_BOTH, 1 },
    {   600, KC_VOICE, 2, 0 },
    {   700, KC_GEST, KA_LOOK_NOTE, 0 },
    {  1900, KC_CAM, 0, 190 }, { 1900, KC_FOCUS, FOCUS_BOTH, 0 },     // the hand-off, from her side
    {  2100, KC_GEST, KA_TAKE_NOTE, 0 },
    {  2450, KC_PROP, KYLE_NOTE_JOINT, 1 }, { 2450, KC_TAKE_NOTE, 0, 0 },
    {  2650, KC_PARM, 0, 0 },
    {  3200, KC_CAM, 1, 200 }, { 3200, KC_FOCUS, FOCUS_KYLE, 0 },
    {  3300, KC_GEST, KA_READ, 0 },
    {  6200, KC_GEST, KA_FROM_BROTHER, 0 },
    {  4000, KC_ROOM_FADE, 6000, 0 },     // the save room's music sinks from "this handwriting"...
    {  5000, KC_MUSIC, 4000, 0 },         // ...as "Long Lost Friend" rises under it
    {  7900, KC_GEST, KA_PLEAD, 0 },
    { 10400, KC_CAM, 0, 240 }, { 10400, KC_FOCUS, FOCUS_PLAYER, 0 },
    { 10900, KC_PNOD, 0, 0 },
    { 12800, KC_CAM, 1, 160 }, { 12800, KC_FOCUS, FOCUS_KYLE, 0 },
    { 12800, KC_GEST, KA_SORRY, 0 },
    { 16300, KC_GEST, KA_NIGHTMARE, 0 },
    { 18400, KC_GEST, KA_MY_HEAD, 0 },
    { 20800, KC_GEST, KA_MY_NAME, 0 },
    { 21900, KC_GEST, KA_THANKS, 0 },
    { 21900, KC_ZOOM, 130, 800 }, { 21900, KC_FOCUS, FOCUS_BOTH, 1 },
    { 23800, KC_ZOOM, 150, 800 }, { 23800, KC_FOCUS, FOCUS_KYLE, 1 },
    { 23800, KC_GEST, KA_ACCORDING, 0 },
    { 26400, KC_GEST, KA_POCKET, 0 },
    { 26900, KC_PROP, KYLE_NOTE_JOINT, 0 },
    { 29200, KC_GEST, KA_CAREFUL, 0 },
    { 29200, KC_CAM, 0, 130 }, { 29200, KC_FOCUS, FOCUS_BOTH, 0 },
    { 31800, KC_GEST, KA_HERB, 0 },
    { 32400, KC_PROP, KYLE_HERB_JOINT, 1 },
    { 33100, KC_PARM, 2, 0 },
    { 33800, KC_GIVE_HERB, 0, 0 }, { 33800, KC_PROP, KYLE_HERB_JOINT, 0 },
    { 34000, KC_GEST, KA_GOODBYE, 0 }, { 34000, KC_PARM, 0, 0 },
    { 35400, KC_ZOOM, 100, 900 },
    { 35500, KC_NEXT, SEC_EXIT, 0 },
};

// Out by the door, round her side (cameo/tools/blocking.py).
static const KCue s_kExit[] = {
    {   0, KC_FACE, 0, 0 }, { 0, KC_MUSIC_AFTER, 0, 0 },
    {   0, KC_WALK, 8500, 5900 },
    {   0, KC_WAIT_KYLE, 0, 0 },
    { 100, KC_WALK, 8600, 9300 },
    { 100, KC_WAIT_KYLE, 0, 0 },
    { 200, KC_END, CAMEO_KYLE_MET, 0 },
};

static const KCue* const s_kSections[SEC_COUNT] = { s_kEnter, s_kA, s_kShoo, s_kReturn, s_kB, s_kExit };
static const int s_kSectionLen[SEC_COUNT] = {
    (int)(sizeof(s_kEnter) / sizeof(KCue)), (int)(sizeof(s_kA) / sizeof(KCue)),
    (int)(sizeof(s_kShoo) / sizeof(KCue)), (int)(sizeof(s_kReturn) / sizeof(KCue)),
    (int)(sizeof(s_kB) / sizeof(KCue)), (int)(sizeof(s_kExit) / sizeof(KCue)),
};

enum { KS_NONE, KS_WAITING, KS_PLAYING, KS_IDLE };
static int s_kState;
static bool s_kSeated;           // he is on the bed (the camera aims lower)
static bool s_kSitStarted;       // the sitting loop has been started after the room loaded
static int s_kSection, s_kCue;
static unsigned int s_kSecStart;
static int s_kAfterEnter, s_kAfterA;
static bool s_kWalking, s_kFacing;
static int s_kTurnTo;            // absolute angle to turn to, -1 none
static int s_kPending;           // a gesture held back until his walk arrives, 0 none
static bool s_kPendingLoop;
static bool s_kProp[2];          // note, herb shown
static unsigned int s_kSlideStart, s_kSlideMs;
static int s_kSlideX0, s_kSlideZ0, s_kSlideX1, s_kSlideZ1;

// the player
static bool s_pWalking, s_pFacing;
static int s_pWalkX, s_pWalkZ;
static unsigned int s_pWalkStart;

// camera
static float s_zoom = 1.0f, s_zoomFrom = 1.0f, s_zoomTo = 1.0f;
static unsigned int s_zoomStart, s_zoomMs;
static int s_focus;
static float s_fx = 320.0f, s_fy = 240.0f;
static bool s_focusSnap;

static void kyle_gesture(Entity* k, int anim, bool loop)
{
    k->state = 8;
    k->ignore_player_flag = 0;
    k->action_behavior = 1;
    k->action_state = 0;
    k->animationId = (unsigned char)anim;
    k->scd_anim_param = KYLE_DONE_FLAG;
    k->scd_entity_flags = loop ? 0x10 : 0;
    k->scd_timer = 0;
}

static void kyle_walk(Entity* k, int x, int z)
{
    FUN_00473f10((int*)g_SysFlags, KYLE_DONE_FLAG);
    k->state = 8;
    k->ignore_player_flag = 0;
    k->action_behavior = 2;
    k->action_state = 0;
    k->collisionFlags &= 0x7F;
    k->unk_c6 = (short)x;
    k->unk_c8 = (short)z;
    k->scd_anim_param = KYLE_DONE_FLAG;
    k->scd_timer = 0x60;
    k->scd_entity_flags = 0;
    s_kWalking = true;
}

static void kyle_props(Entity* k)
{
    if (k->jointCount <= KYLE_HERB_JOINT || k->jointsStructs == NULL) return;
    k->jointsStructs[KYLE_NOTE_JOINT].flags = s_kProp[0] ? 3 : 0;
    k->jointsStructs[KYLE_HERB_JOINT].flags = s_kProp[1] ? 3 : 0;
}

static bool player_has_note(void)
{
    ItemSlot* pockets = (ItemSlot*)g_ItemSlotsPointer;
    for (int i = 0; i < pocket_count(); i++) {
        if (pockets[i].Id == CAMEO_ITEM_NOTE) return true;
    }
    return false;
}

static void take_note(void)
{
    ItemSlot* pockets = (ItemSlot*)g_ItemSlotsPointer;
    for (int i = 0; i < pocket_count(); i++) {
        if (pockets[i].Id == CAMEO_ITEM_NOTE) {
            pockets[i].Id = 0;
            pockets[i].qty = 0;
        }
    }
    s_itemsDirty = true;
    dbg_printf("[cameo] Kyle has the note\n");
}

// ---- the player's arm and head --------------------------------------------
// Her left arm (joints 12-14) held out to him, the poses as offsets from where her
// idle had it; a nod is her head (joint 1) going down and up.
static const short s_pArmPoses[3][3][3] = {
    { {0, 0, 0}, {0, 0, 0}, {0, 0, 0} },
    { {0, 0, -650}, {0, 0, -200}, {0, 0, 0} },       // the note held out
    { {0, 0, -720}, {0, 0, -260}, {0, 0, 0} },       // reaching for the herb
};
static int s_pArmPose, s_pArmShown;
static float s_pArmT;
static bool s_pArmLocked;
static SVECTOR s_pArmBase[3];
static unsigned int s_pNodStart;
static bool s_pNodding;
static SVECTOR s_pHeadBase;

static void player_joint_set(JointStruct* j, const SVECTOR& base, float t, const short* d)
{
    j->rotation.x = (short)(base.x + (int)(t * d[0]));
    j->rotation.y = (short)(base.y + (int)(t * d[1]));
    j->rotation.z = (short)(base.z + (int)(t * d[2]));
    RotMatrix(&j->rotation, &j->transform);
}

static void player_joints_update(void)
{
    PlayerEntity* p = &g_playerEntity;
    if (p->jointsStructs == NULL || p->jointCount < 15) return;
    JointStruct* arm = &p->jointsStructs[12];

    if (s_pArmPose != 0 && !s_pArmLocked) {
        for (int k = 0; k < 3; k++) {
            s_pArmBase[k] = arm[k].rotation;
            arm[k].flags |= 0x10;
        }
        s_pArmLocked = true;
        s_pArmT = 0.0f;
    }
    if (s_pArmLocked) {
        if (s_pArmPose != 0) s_pArmShown = s_pArmPose;
        if (s_pArmPose != 0) {
            s_pArmT += 0.08f;
            if (s_pArmT > 1.0f) s_pArmT = 1.0f;
        } else {
            s_pArmT -= 0.08f;
            if (s_pArmT < 0.0f) s_pArmT = 0.0f;
        }
        const float e = s_pArmT * s_pArmT * (3.0f - 2.0f * s_pArmT);
        for (int k = 0; k < 3; k++) player_joint_set(&arm[k], s_pArmBase[k], e, s_pArmPoses[s_pArmShown][k]);
        if (s_pArmPose == 0 && s_pArmT <= 0.0f) {
            for (int k = 0; k < 3; k++) arm[k].flags &= ~0x10;
            s_pArmLocked = false;
        }
    }

    if (s_pNodding) {
        JointStruct* head = &p->jointsStructs[1];
        const unsigned int ms = plat_time_ms() - s_pNodStart;
        static const short nod[3] = { 0, 0, 170 };
        float t = ms < 450 ? ms / 450.0f : ms < 700 ? 1.0f : ms < 1150 ? 1.0f - (ms - 700) / 450.0f : 0.0f;
        t = t * t * (3.0f - 2.0f * t);
        player_joint_set(head, s_pHeadBase, t, nod);
        if (ms >= 1150) {
            head->flags &= ~0x10;
            s_pNodding = false;
        }
    }
}

static void player_nod(void)
{
    PlayerEntity* p = &g_playerEntity;
    if (p->jointsStructs == NULL || p->jointCount < 15 || s_pNodding) return;
    s_pHeadBase = p->jointsStructs[1].rotation;
    p->jointsStructs[1].flags |= 0x10;
    s_pNodStart = plat_time_ms();
    s_pNodding = true;
}

// Turn the player toward (x, z) by at most `step`; returns how far off she still is.
static int player_turn_toward(int x, int z, int step)
{
    PlayerEntity* p = &g_playerEntity;
    Entity* saved = ENTITY;
    ENTITY = (Entity*)p;
    const int toward = getAngleTowardsTarget(x, z);
    ENTITY = saved;
    int full = (toward - (p->directionAngle & 0xFFF)) & 0xFFF;    // turn_toward_target's sense
    if (full >= 0x800) full -= 0x1000;
    int d = full > step ? step : (full < -step ? -step : full);
    p->directionAngle = (short)((p->directionAngle + d) & 0xFFF);
    return full - d;
}

// ---- the camera ------------------------------------------------------------
static void kyle_cut(int cam)
{
    if (cam == g_roomCameraId) return;
    g_roomCameraId = (unsigned char)cam;
    // the same walk cmd_cut_lock_set does to find the camera's group of zones
    unsigned int zonePtr = (unsigned int)g_RdtPointer->cam_switch_zones;
    while (*(U16U*)(zonePtr + 2) != (unsigned short)cam && *(U16U*)(zonePtr + 2) != 0xFFFF) {
        zonePtr += 0x14;
    }
    g_CurrentRdtDataTypePtr = (void*)zonePtr;
    cut_set();
    // cut_set holds the old picture two frames (StMask 0,2); the new background and its masks
    // are ready by now, and in a scene those held frames read as a stutter on every cut.
    StMask(1, 0);
}

// A point of the room on the 640x480 picture, through the current camera (the same
// pinhole the game's renderer uses: cameo/tools/room_shot.py View).
static bool cam_project(float x, float y, float z, float* sx, float* sy)
{
    const RDT_Camera* c = (const RDT_Camera*)((const char*)g_RdtPointer + sizeof(RDT)) + g_roomCameraId;
    float fx = (float)(c->cam_to_x - c->cam_from_x);
    float fy = (float)(c->cam_to_y - c->cam_from_y);
    float fz = (float)(c->cam_to_z - c->cam_from_z);
    float n = sqrtf(fx * fx + fy * fy + fz * fz);
    if (n < 1.0f) return false;
    fx /= n; fy /= n; fz /= n;
    float rx = fz, rz = -fx;
    n = sqrtf(rx * rx + rz * rz);
    if (n < 1e-6f) return false;
    rx /= n; rz /= n;
    const float dx = fy * rz, dy = fz * rx - fx * rz, dz = -fy * rx;    // f x r (r.y = 0)
    const float px = x - (float)c->cam_from_x, py = y - (float)c->cam_from_y, pz = z - (float)c->cam_from_z;
    const float depth = px * fx + py * fy + pz * fz;
    if (depth < 100.0f) return false;
    *sx = 2.0f * (160.0f + (px * rx + pz * rz) * (float)c->fov / depth);
    *sy = 2.0f * (120.0f + (px * dx + py * dy + pz * dz) * (float)c->fov / depth);
    return true;
}

static void camera_update(Entity* k)
{
    const unsigned int now = plat_time_ms();
    if (s_zoomMs == 0 || now - s_zoomStart >= s_zoomMs) {
        s_zoom = s_zoomTo;
    } else {
        float t = (float)(now - s_zoomStart) / (float)s_zoomMs;
        t = t * t * (3.0f - 2.0f * t);
        s_zoom = s_zoomFrom + (s_zoomTo - s_zoomFrom) * t;
    }

    const PlayerEntity* p = &g_playerEntity;
    const float kyleHead = s_kSeated ? -1800.0f : -2250.0f;     // his head, at 0.9 of Barry's size
    float kx, ky, px, py, tx, ty;
    const bool okK = cam_project((float)k->scaMatrixData.localMatrix.t[0], kyleHead,
                                 (float)k->scaMatrixData.localMatrix.t[2], &kx, &ky);
    const bool okP = cam_project((float)p->scaMatrixData.localMatrix.t[0], -2300.0f,
                                 (float)p->scaMatrixData.localMatrix.t[2], &px, &py);
    if (s_focus == FOCUS_KYLE && okK) { tx = kx; ty = ky + 40.0f; }
    else if (s_focus == FOCUS_PLAYER && okP) { tx = px; ty = py + 40.0f; }
    else if (okK && okP) { tx = (kx + px) * 0.5f; ty = (ky + py) * 0.5f + 60.0f; }
    else { tx = 320.0f; ty = 240.0f; }
    if (s_focusSnap) {
        s_fx = tx; s_fy = ty;
        s_focusSnap = false;
    } else {
        s_fx += (tx - s_fx) * 0.12f;
        s_fy += (ty - s_fy) * 0.12f;
    }
    // keep the magnified picture inside the room's background
    const float hw = 320.0f / s_zoom, hh = 240.0f / s_zoom;
    float fx = s_fx < hw ? hw : (s_fx > 640.0f - hw ? 640.0f - hw : s_fx);
    float fy = s_fy < hh ? hh : (s_fy > 480.0f - hh ? 480.0f - hh : s_fy);
#ifdef RE1_DREAMCAST
    dc_view_zoom(s_zoom, fx, fy);
#else
    (void)fx; (void)fy;
#endif
}

static void kyle_release(void)
{
    bg_keep_off();
    if (s_itemsDirty) {
        LoadHeldItemsImages();
        s_itemsDirty = false;
    }
    s_pArmPose = 0;
    s_pWalking = false;
    s_pFacing = false;
    g_main_state_flags &= ~MSF_CAMERA_LOCK;
    s_zoom = s_zoomFrom = s_zoomTo = 1.0f;
    s_zoomMs = 0;
#ifdef RE1_DREAMCAST
    dc_view_zoom(1.0f, 320.0f, 240.0f);
#endif
}

static void kyle_end(Entity* k, int progress)
{
    g_CameoProgress |= (unsigned char)progress;
    if (progress & CAMEO_KYLE_MET) {
        // gone through the door: hidden in place, as Brian is after his scene
        k->state = 1;
        k->ignore_player_flag = 0;
        k->action_behavior = 0;
        k->action_state = 0;
        k->scd_entity_flags |= 0x40;
        s_kProp[0] = s_kProp[1] = false;
        for (int j = 0; j < k->jointCount; j++) {
            k->jointsStructs[j].flags = 0;
        }
        k->scaMatrixData.localMatrix.t[0] = 8600;
        k->scaMatrixData.localMatrix.t[2] = 12600;
        k->position.x = 8600;
        k->position.z = 12600;
    }
    kyle_release();
    s_kState = (progress & CAMEO_KYLE_MET) ? KS_NONE : KS_IDLE;
    dbg_printf("[cameo] Kyle's scene over (progress %02X)\n", (unsigned int)g_CameoProgress);
}

static void kyle_section(int sec)
{
    if (sec == NEXT_AFTER_ENTER) sec = s_kAfterEnter;
    if (sec == NEXT_AFTER_A) sec = s_kAfterA;
    s_kSection = sec;
    s_kCue = 0;
    s_kSecStart = plat_time_ms();
    dbg_printf("[cameo] Kyle: section %d\n", sec);
}

static void kyle_spawned(void)
{
    s_kState = KS_WAITING;
    s_kSeated = true;
    s_kSitStarted = false;
    s_kProp[0] = s_kProp[1] = false;
    s_kWalking = s_kFacing = false;
    s_kTurnTo = -1;
    s_kPending = 0;
    s_kSlideMs = 0;
    s_pWalking = s_pFacing = false;
    s_pArmPose = 0;
}

static void kyle_update(void)
{
    if (s_kyleSlot < 0 || s_kState == KS_NONE) return;
    Entity* k = &g_EnemiesList[s_kyleSlot];
    if ((k->status_flags & 1) == 0 || k->jointsStructs == NULL) return;
    kyle_props(k);
    // State 0 is the character's own set-up (char_init_barry: the joints' rest offsets,
    // shadow, collision); it runs on his first update and must not be taken over before.
    if (k->state == 0) return;
    if (!s_kSitStarted) {
        kyle_gesture(k, KA_SIT, true);
        s_kSitStarted = true;
    }
    if (s_kState == KS_IDLE) return;

    PlayerEntity* p = &g_playerEntity;
    const int px = p->scaMatrixData.localMatrix.t[0];
    const int pz = p->scaMatrixData.localMatrix.t[2];

    if (s_kState == KS_WAITING) {
        if ((g_main_state_flags & (MSF_DOOR_TRANSITION | MSF_ROOM_TRANSITION | MSF_FADE_ACTIVE |
                                   MSF_MENU_PENDING | MSF_MENU_ACTIVE)) != 0) return;
        const bool hasNote = player_has_note();
        const bool shooed = (g_CameoProgress & CAMEO_KYLE_SHOOED) != 0;
        if (!hasNote && shooed) {
            s_kState = KS_IDLE;           // he has had his say; he sits
            return;
        }
        s_kAfterEnter = shooed ? SEC_RETURN : SEC_A;
        s_kAfterA = hasNote ? SEC_B : SEC_SHOO;
        g_main_state_flags |= MSF_CAMERA_LOCK;
        s_zoom = s_zoomFrom = s_zoomTo = 1.0f;
        s_zoomMs = 0;
        s_focusSnap = true;
        s_kState = KS_PLAYING;
        kyle_section(SEC_ENTER);
        dbg_printf("[cameo] Kyle's scene starts (note %d, shooed %d)\n", hasNote ? 1 : 0, shooed ? 1 : 0);
    }

    // the player: walks in, stands and listens (a blank pad but for the walk's "forward")
    bool forward = false;
    if (s_pWalking) {
        const int dx = s_pWalkX - px, dz = s_pWalkZ - pz;
        const bool there = dx * dx + dz * dz < 300 * 300;
        if (there || plat_time_ms() - s_pWalkStart > 6000) {
            s_pWalking = false;
        } else {
            const int off = player_turn_toward(s_pWalkX, s_pWalkZ, 0x50);
            forward = off > -0x180 && off < 0x180;
        }
    } else if (s_pFacing) {
        player_turn_toward(k->scaMatrixData.localMatrix.t[0], k->scaMatrixData.localMatrix.t[2], 0x30);
    }
    g_PlayerDpadHeld = forward ? 1 : 0;
    g_PlayerDpadPressed = 0;
    g_PlayerPadHeld = 0;

    // his walk
    if (s_kWalking && Flg_ck((int)g_SysFlags, KYLE_DONE_FLAG) != 0) {
        s_kWalking = false;
        if (s_kPending != 0) {
            kyle_gesture(k, s_kPending, s_kPendingLoop);
            s_kPending = 0;
        }
    }
    if (!s_kWalking) {
        if (s_kTurnTo >= 0) {
            int d = ((s_kTurnTo - k->angle) & 0xFFF);
            if (d > 0x800) d -= 0x1000;
            if (d > 0x40) d = 0x40;
            if (d < -0x40) d = -0x40;
            k->angle = (short)((k->angle + d) & 0xFFF);
            if (d == 0) s_kTurnTo = -1;
        } else if (s_kFacing) {
            face_toward(k, px, pz, 0x40);
        }
    }
    if (s_kSlideMs != 0) {
        const unsigned int ms = plat_time_ms() - s_kSlideStart;
        float t = ms >= s_kSlideMs ? 1.0f : (float)ms / (float)s_kSlideMs;
        t = t * t * (3.0f - 2.0f * t);
        const int x = s_kSlideX0 + (int)((s_kSlideX1 - s_kSlideX0) * t);
        const int z = s_kSlideZ0 + (int)((s_kSlideZ1 - s_kSlideZ0) * t);
        k->scaMatrixData.localMatrix.t[0] = x;
        k->scaMatrixData.localMatrix.t[2] = z;
        k->position.x = x;
        k->position.z = z;
        if (ms >= s_kSlideMs) s_kSlideMs = 0;
    }

    {
        // a frame that took long (a load in the middle of the scene shows here)
        static unsigned int s_lastFrame;
        const unsigned int t = plat_time_ms();
        if (s_lastFrame != 0 && t - s_lastFrame > 60) {
            dbg_printf("[cameo] slow frame %u ms (section %d at %u ms)\n", t - s_lastFrame, s_kSection, t - s_kSecStart);
        }
        s_lastFrame = t;
    }

    // the cues
    while (s_kState == KS_PLAYING && s_kCue < s_kSectionLen[s_kSection]) {
        const unsigned int now = plat_time_ms();
        const KCue& c = s_kSections[s_kSection][s_kCue];
        if (now - s_kSecStart < c.ms) break;
        if (c.what == KC_WAIT_PLAYER || c.what == KC_WAIT_KYLE) {
            const bool waiting = c.what == KC_WAIT_PLAYER ? s_pWalking : s_kWalking;
            if (waiting) {
                s_kSecStart = now - c.ms;     // the section's clock stands still
                break;
            }
            s_kCue++;
            continue;
        }
        s_kCue++;
        switch (c.what) {
        case KC_VOICE:
            dc_voice_play_file(c.a == 1 ? "kyle01" : "kyle02");
            break;
        case KC_GEST:
        case KC_GEST_LOOP:
            if (s_kWalking) {
                s_kPending = c.a;
                s_kPendingLoop = c.what == KC_GEST_LOOP;
            } else {
                kyle_gesture(k, c.a, c.what == KC_GEST_LOOP);
            }
            s_kSeated = c.a == KA_SIT || c.a == KA_SIT_DOWN;
            break;
        case KC_WALK:     kyle_walk(k, c.a, c.b); break;
        case KC_FACE:     s_kFacing = c.a != 0; s_kTurnTo = -1; break;
        case KC_TURN:     s_kTurnTo = c.a; s_kFacing = false; break;
        case KC_SIT_SLIDE:
        case KC_RISE_SLIDE:
            // onto the bed as he sits, off it as he stands (he is inside its collision box when seated)
            s_kSlideX0 = k->scaMatrixData.localMatrix.t[0];
            s_kSlideZ0 = k->scaMatrixData.localMatrix.t[2];
            s_kSlideX1 = KYLE_SEAT_X;
            s_kSlideZ1 = c.what == KC_SIT_SLIDE ? KYLE_SEAT_Z : KYLE_RISE_Z;
            s_kSlideStart = now;
            s_kSlideMs = (unsigned int)c.a;
            break;
        case KC_PROP:     s_kProp[c.a == KYLE_HERB_JOINT ? 1 : 0] = c.b != 0; kyle_props(k); break;
        case KC_CAM:
            kyle_cut(c.a);
            s_zoom = s_zoomFrom = s_zoomTo = (float)c.b / 100.0f;
            s_zoomMs = 0;
            s_focusSnap = true;
            break;
        case KC_ZOOM:
            s_zoomFrom = s_zoom;
            s_zoomTo = (float)c.a / 100.0f;
            s_zoomStart = now;
            s_zoomMs = (unsigned int)c.b;
            break;
        case KC_FOCUS:    s_focus = c.a; s_focusSnap = c.b == 0; break;     // b: ease over to it
        case KC_PWALK:
            s_pWalkX = c.a;
            s_pWalkZ = c.b;
            s_pWalkStart = now;
            s_pWalking = true;
            s_pFacing = false;
            break;
        case KC_PFACE:    s_pFacing = c.a != 0; break;
        case KC_PARM:     s_pArmPose = c.a; break;
        case KC_PNOD:     player_nod(); break;
        case KC_TAKE_NOTE: take_note(); break;
        case KC_GIVE_HERB:
            dbg_printf("[cameo] the green herb: %s\n", give_item(ITEM_GREEN_HERB, 1, true) ? "given" : "no room anywhere");
            break;
        case KC_ROOM_FADE:
            s_roomFading = true;
            s_roomFadeStart = now;
            s_roomFadeMs = (unsigned int)c.a;
            break;
        case KC_MUSIC:
            music_start();
            s_musicRiseStart = now;
            s_musicRiseMs = (unsigned int)c.a;
            break;
        case KC_MUSIC_AFTER: s_musicTarget = MUSIC_AFTER; break;
        case KC_NEXT:     kyle_section(c.a); return;
        case KC_END:      kyle_end(k, c.a); return;
        }
    }
    if (s_kState == KS_PLAYING) camera_update(k);
}

// ---- model inspection (test script "INSPECT <mode * 1000 + zoom * 100>") ---------------
// The camera zoomed onto the player's shoulders while she turns on the spot (mode 1; mode 3
// slowly) or walks in small circles (mode 2), so burst screenshots show every side of the
// model up close: for seams, overlapping pieces and parts that pop in and out. Mode 0 stops
// it. Use a quiet one-camera room (ROOM 3 03): in 0 00 a room script moved her and cut cameras.
static int s_inspectMode;
static float s_inspectZoom = 1.0f;
static int s_pinX, s_pinZ, s_pinMode;

void cameo_inspect(int code)
{
    s_inspectMode = code / 1000;
    s_inspectZoom = (float)(code % 1000) / 100.0f;
    s_pinMode = 0;
    if (s_inspectZoom < 1.0f) s_inspectZoom = 1.0f;
    dbg_printf("[inspect] mode %d zoom %.2f\n", s_inspectMode, (double)s_inspectZoom);
#ifdef RE1_DREAMCAST
    if (s_inspectMode == 0) dc_view_zoom(1.0f, 320.0f, 240.0f);
#endif
    if (s_inspectMode == 0) g_main_state_flags &= ~MSF_CAMERA_LOCK;
}

static void inspect_update(void)
{
    if (s_inspectMode == 0) return;
    if ((g_main_state_flags & (MSF_DOOR_TRANSITION | MSF_ROOM_TRANSITION | MSF_FADE_ACTIVE |
                               MSF_MENU_PENDING | MSF_MENU_ACTIVE)) != 0) return;
    g_main_state_flags |= MSF_CAMERA_LOCK;     // no cuts while she turns
    PlayerEntity* p = &g_playerEntity;
    // Modes 1 and 3 hold her on the spot where they began.
    if (s_pinMode != s_inspectMode) {
        s_pinMode = s_inspectMode;
        s_pinX = p->scaMatrixData.localMatrix.t[0];
        s_pinZ = p->scaMatrixData.localMatrix.t[2];
    }
    if (s_inspectMode != 2) {
        p->scaMatrixData.localMatrix.t[0] = s_pinX;
        p->scaMatrixData.localMatrix.t[2] = s_pinZ;
    }
    // turned by hand a little each frame (mode 2 walks forward while turning: circles,
    // mode 3 turns slowly)
    static const short kTurn[4] = { 0, 12, 28, 4 };
    p->directionAngle = (short)((p->directionAngle + kTurn[s_inspectMode & 3]) & 0xFFF);
    g_PlayerDpadHeld = (s_inspectMode == 2) ? 1 : 0;
    g_PlayerDpadPressed = 0;
    g_PlayerPadHeld = 0;
    float sx, sy;
    if (cam_project((float)p->scaMatrixData.localMatrix.t[0], -1900.0f,
                    (float)p->scaMatrixData.localMatrix.t[2], &sx, &sy)) {
        const float hw = 320.0f / s_inspectZoom, hh = 240.0f / s_inspectZoom;
        if (sx < hw) sx = hw;
        if (sx > 640.0f - hw) sx = 640.0f - hw;
        if (sy < hh) sy = hh;
        if (sy > 480.0f - hh) sy = 480.0f - hh;
#ifdef RE1_DREAMCAST
        dc_view_zoom(s_inspectZoom, sx, sy);
#endif
    }
}

void cameo_scene_update(void)
{
    music_update();
    brian_update();
    kyle_update();
    inspect_update();
}

void cameo_after_player(void)
{
    if (s_kState == KS_PLAYING || s_pArmLocked || s_pNodding) player_joints_update();
}

// The Dreamcast input script's "CAMEO <v>": cameoProgress = the low byte; with 256 added,
// Brian's note goes into a pocket as if his scene had played.
void cameo_script(int v)
{
    if (v >= 0x10000) {                 // a test of the status screen: item (v >> 8) & 0xFF, quantity v & 0xFF
        give_item((unsigned char)((v >> 8) & 0xFF), (unsigned char)(v & 0xFF));
        return;
    }
    g_CameoProgress = (unsigned char)(v & 0xFF);
#ifdef RE1_DREAMCAST
    g_dcSet.brothers = 1;               // a test of the scenes wants the scenario on
#endif
    if ((v & 0x100) != 0 && !player_has_note()) cameo_give_note();
    dbg_printf("[cameo] script: progress %02X, note %d\n", (unsigned int)g_CameoProgress,
               player_has_note() ? 1 : 0);
}
