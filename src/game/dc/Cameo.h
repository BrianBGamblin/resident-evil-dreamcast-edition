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

// g_BioCard.cameoProgress bits (saved with the game).
#define CAMEO_BRIAN_MET   0x01   // Brian's scene in the tool shed has played; the player has his note
