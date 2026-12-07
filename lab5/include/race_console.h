#pragma once
#include "options.h"

class RaceConsole {
public:
    explicit RaceConsole(const Options& options);
    int run();
private:
    Options options_;
};
