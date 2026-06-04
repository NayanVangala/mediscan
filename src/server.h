#pragma once
#include "state.h"

void server_run(SharedState *s, int port); /* blocks; call from main thread */
