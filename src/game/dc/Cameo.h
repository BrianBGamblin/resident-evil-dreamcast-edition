// Cameo.h - port-added characters: Brian and Kyle, the mansion's landscapers.
// Not part of the original game in any release.
#pragma once

struct Entity;

// Called from room_set once the room's own script has placed its characters and
// before their models load: adds the cameo character for this room, if it has one.
void cameo_room_spawn(void);

// The model file for a cameo character, or NULL for everybody else.
const char* cameo_emd_path(const Entity* em);
