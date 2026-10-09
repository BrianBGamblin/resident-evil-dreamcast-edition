// audio_null.cpp - silent sound backend for the Dreamcast bring-up.
//
// Placeholder for the real AICA backend: every bank "loads" and reports
// stopped, so scripted waits on a voice finishing fall straight through.
#include <string.h>

#include "Globals.h"
#include "marni/MarniSound.h"

DirectSound::DirectSound(HWND hwnd)
{
    (void)hwnd;
    memset(this, 0, sizeof(*this));
    // The shared wrappers gate on the DWORD at +0x10 (see SoundApi.cpp); the
    // named field at +0x14 is the original's own initialised flag.
    *(int*)((BYTE*)this + 0x10) = 1;
    m_bInitialized = 1;
}

void DirectSound::compact(void) {}
int  DirectSound::GetStatus(int) { return 0; }
void DirectSound::Release(void) {}
void DirectSound::Reload(void) {}
void DirectSound::DestroySound(int) {}
int  DirectSound::NewDirectSoundBuffer(DWORD*) { return 0; }
void DirectSound::StopSound(int) {}
void DirectSound::PlaySound(int, unsigned int) {}
void DirectSound::SetVol(int, int) {}
void DirectSound::SetPan(int, int) {}
int  DirectSound::GetVol(int) { return 0; }
int  DirectSound::CreateSound(const char*) { return 0; }
void DirectSound::ErrorRoutine(int) {}

void InitializeSoundSystem(void)
{
    DirectSound* mgr = new DirectSound(NULL);
    g_pDirectSound = mgr;
    g_SoundManager = (void*)mgr;
}

void CleanupSoundManagerResources(void) {}
