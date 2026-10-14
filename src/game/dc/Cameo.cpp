// Cameo.cpp - port-added characters: Brian and Kyle, the mansion's landscapers.
//
// Neither is in any release of the game. Each is a model of his own on Barry's
// skeleton (id 34), placed the way a room script places a character: one
// enemy_set record handed to cmd_enemy_set, so everything downstream (model
// load, joints, shadow, collision) is the game's own path. Only the model file
// differs, and LoadEntityEMD asks cameo_emd_path for it.
#include "../../Globals.h"
#include "../../DebugPrint.h"
#include "../Entities.h"
#include "Cameo.h"
#include <cstring>

extern int cmd_enemy_set(void);

struct CameoSpot {
    unsigned char stage;      // base stage row (get_stage_id)
    unsigned char room;
    const char*   emd;
    short         x, y, z;
    unsigned short angle;     // 4096 to the turn
};

static const CameoSpot s_spots[] = {
    // Brian: the tool shed between the mansion and the courtyard.
    { 0, 0x1B, "enemy/brian.emd",    6300, 0, 5900, 0x800 },
    // Kyle: the guardhouse save room, sitting on the bed.
    { 3, 0x03, "enemy/kyle_sit.emd", 7600, 0, 3000, 0xC00 },
};

#define CAMEO_SLOTS 16
static const char* s_slotEmd[CAMEO_SLOTS];

const char* cameo_emd_path(const Entity* em)
{
    int slot = (int)(em - g_EnemiesList);
    if (slot < 0 || slot >= CAMEO_SLOTS) return NULL;
    return s_slotEmd[slot];
}

void cameo_room_spawn(void)
{
    memset(s_slotEmd, 0, sizeof(s_slotEmd));
    if ((g_main_state_flags2 & MSF2_ATTRACT_DEMO) != 0) return;

    const CameoSpot* spot = NULL;
    for (unsigned int i = 0; i < sizeof(s_spots) / sizeof(s_spots[0]); i++) {
        if (s_spots[i].stage == get_stage_id() && s_spots[i].room == g_roomId) {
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
    dbg_printf("[cameo] stage %u room %02X: %s in slot %d\n",
               (unsigned int)get_stage_id(), (unsigned int)g_roomId, spot->emd, slot);
}
