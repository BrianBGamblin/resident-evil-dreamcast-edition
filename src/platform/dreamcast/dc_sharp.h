// dc_sharp.h - SHARP PICTURES: the room pictures and their cut-out pages at twice the size
// (dc_sharp.cpp).
#pragma once

#include <stdint.h>

// The texture the next upload of a w x h picture takes instead of converting the game's pixels
// (MarniDX::CreateTexture): a VQ texture as the chip reads it, texW x texH texels, `scale` the
// log2 of texture texels per game texel. data == NULL: none.
struct DcSharpTexture {
    const uint8_t* data;
    int size;
    int w, h;
    int texW, texH;
    int alpha;          // ARGB1555 (a cut-out page), else RGB565
    int scale;
    int smooth;         // always drawn smoothed (a model's skin: twice the texels on a small model)
};
extern DcSharpTexture dc_sharp_next;

int dc_sharp_have(void);            // the disc carries the HD/ folder
void dc_sharp_disarm(void);         // drop the armed texture (after the upload, or when unused)

// Room.cpp, as a room's pictures are cached: a background's .pvq into dst (room bytes free there),
// returning the bytes it takes (0: none - load the .pak); then where the backgrounds end; then each
// camera's cut-out page is noted (gamePath NULL: the page kept inside the room file) and all are
// read after the room's objspr paks.
int dc_sharp_cache_bg(const char* gamePath, int cam, void* dst, int room);
void dc_sharp_bg_end(int cacheBytes);
void dc_sharp_note_page(const char* gamePath, int cam);
void dc_sharp_cache_pages(void);        // after the room's objspr paks: every noted page

// Room.cpp, as a camera is shown: arm its sharp background (and write the w x h stand-in picture
// to ps1) or its cut-out page. 0: none - the game's own picture goes up as before.
int dc_sharp_bg(int cam, uint16_t* ps1, int w, int h);
int dc_sharp_page(int cam);

// MarniSystem.cpp, as a model's palette becomes a texture: arm its skin, the file named after the
// model (`key`, MarniSystem.cpp's HdModelKeyFor) and the palette. 0: none.
int dc_sharp_model(const char* key, int palette, int w, int h);

// The switch in DREAMCAST OPTIONS (dcopt.cpp) asks for this room's pictures again; GameLoop.cpp does it
// at its camera check (dc_sharp_reload_due: 1 once, while the room's own picture is the one up, which
// Room.cpp and Rendering.cpp report).
void dc_sharp_setting_changed(void);

// MarniDX::CreateTexture, with nothing armed: a texture made from a loaded file's bytes (the status
// screen, item pictures, files) takes its sharp version when the disc has one. 1: armed.
int dc_sharp_from_file(const void* pixels, int w, int h);
int dc_sharp_reload_due(void);
void dc_sharp_room_picture(void);
void dc_sharp_other_picture(void);
