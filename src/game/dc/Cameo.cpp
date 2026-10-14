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
#include <cstdio>
#include <cstring>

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

static const CameoSpot s_spots[] = {
    // Brian: the tool shed between the mansion and the courtyard, until he has met the player.
    { CAMEO_SHED_STAGE, CAMEO_SHED_ROOM, "enemy/brian_sc.emd", 2700, 0, 4200, 0x800, CAMEO_BRIAN_MET },
    // Kyle: the guardhouse save room, sitting on the bed.
    { 3, 0x03, "enemy/kyle_sit.emd", 7600, 0, 3000, 0xC00, 0 },
};

#define CAMEO_SLOTS 16
static const char* s_slotEmd[CAMEO_SLOTS];
static int s_brianSlot = -1;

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

static void music_start(void)
{
    if (s_musicBank != 0) return;
    char path[260];
    sprintf(path, "%s", GAME_DATA_ROOT "sound\\bgm_56.wav");
    findAndOpenFile(path);
    s_musicBank = loadSndBankFromWav(path);
    if (s_musicBank == 0) return;
#ifdef RE1_DREAMCAST
    dc_audio_mark_music(s_musicBank);
#endif
    s_musicVol = MUSIC_SILENT;
    s_musicTarget = MUSIC_UNDER;
    pan_set(s_musicBank, 0);
    set_volume(s_musicBank, s_musicVol);
    SetSndSlot(s_musicBank, 1);          // 1 = loop the whole track, as g_BgmLoopTable does
}

static void music_stop(void)
{
    if (s_musicBank == 0) return;
    destroySndBank(s_musicBank);         // the Dreamcast backend fades a music bank out first
    s_musicBank = 0;
}

static void music_update(void)
{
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
    memset(s_slotEmd, 0, sizeof(s_slotEmd));
    s_brianSlot = -1;
    s_sceneStep = -1;
    if ((g_main_state_flags2 & MSF2_ATTRACT_DEMO) != 0) return;

    const CameoSpot* spot = NULL;
    for (unsigned int i = 0; i < sizeof(s_spots) / sizeof(s_spots[0]); i++) {
        if (s_spots[i].stage == get_stage_id() && s_spots[i].room == g_roomId &&
            (g_BioCard.cameoProgress & s_spots[i].skipIf) == 0) {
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
    dbg_printf("[cameo] stage %u room %02X: %s in slot %d\n",
               (unsigned int)get_stage_id(), (unsigned int)g_roomId, spot->emd, slot);
}

// ----------------------------------------------------------------------------
// The CARETAKER'S NOTE
// ----------------------------------------------------------------------------

static constexpr auto s_noteName = STR("CARETAKER'S NOTE\x07");
// Brian's words; spelling and punctuation only. STR's escapes are doubled
// (ItemDescriptions.cpp): \\n a new line, \\p the next page.
static constexpr auto s_noteText = STR("Kyle, if you read this,\\nI'll be in the lounge we\\p "
                                       "always take extra breaks\\nin. I just hope you're\\p "
                                       "all right.\\n                - Brian");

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
static void cameo_give_note(void)
{
    ItemSlot* pockets = (ItemSlot*)g_ItemSlotsPointer;
    const int n = ((g_playerEntity.id & 3) == CHAR_JILL) ? 8 : 6;
    bool placed = false;
    for (int i = 0; i < n && !placed; i++) {
        if (pockets[i].Id == 0) {
            pockets[i].Id = CAMEO_ITEM_NOTE;
            pockets[i].qty = 1;
            placed = true;
        }
    }
    if (placed) {
        LoadHeldItemsImages();           // a pocket shows the picture loaded for it
    }
    for (int i = 0; i < 48 && !placed; i++) {
        if (g_itemboxSlots[i].Id == 0) {
            g_itemboxSlots[i].Id = CAMEO_ITEM_NOTE;
            g_itemboxSlots[i].qty = 1;
            placed = true;
        }
    }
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
    g_BioCard.cameoProgress |= CAMEO_BRIAN_MET;
    s_sceneStep = -1;
    dbg_printf("[cameo] Brian's scene over\n");
}


void cameo_scene_update(void)
{
    music_update();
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
