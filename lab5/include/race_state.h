#pragma once
#include <sys/types.h>

constexpr int MAX_LANES = 8;
constexpr int MAX_LENGTH = 60;

struct RaceState {
    pid_t consolePid = 0;
    int lanes = 0;
    int length = 0;
    int connections = 0;
    bool started = false;
    bool stopped = false;
    int winner = -1;
    bool plain = false;
    pid_t horsePid[MAX_LANES]{};
    bool occupied[MAX_LANES]{};
    int position[MAX_LANES]{};
    char consolePath[128]{};
};
