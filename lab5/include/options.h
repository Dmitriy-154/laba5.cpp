#pragma once
#include <string>

struct Options {
    std::string session = "race";
    int lanes = 3;
    int length = 30;
    int minDelay = 80;
    int maxDelay = 220;
    bool plain = false;
};

Options parseOptions(int argc, char* argv[], bool console);
