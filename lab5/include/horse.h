#pragma once
#include "options.h"
#include "participant.h"

class Horse final : public Participant {
public:
    explicit Horse(const Options& options);
    int run() override;
private:
    Options options_;
};
