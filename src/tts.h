#pragma once
#include "state.h"

/* Speak text in a background thread; broadcasts tts_word + reading_done via WS. */
void tts_speak(const char *text, int rate, SharedState *s);

/* Signal the running TTS process to stop. */
void tts_stop(SharedState *s);
