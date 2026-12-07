#pragma once

class Participant {
public:
    virtual ~Participant() = default;
    virtual int run() = 0;
};
