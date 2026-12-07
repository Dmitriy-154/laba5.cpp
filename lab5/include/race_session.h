#pragma once
#include "race_state.h"
#include <string>

struct SharedBlock;

// Facade for the shared mapping and process-shared synchronization objects.
class RaceSession {
public:
    RaceSession(const std::string& name, int lanes, int length, bool plain);
    explicit RaceSession(const std::string& name);
    ~RaceSession();
    RaceSession(const RaceSession&) = delete;
    RaceSession& operator=(const RaceSession&) = delete;

    RaceState snapshot();
    int join();
    void leave(int lane);
    bool start(bool force);
    bool waitStart();
    bool advance(int lane);
    void stop();
    bool waitFinish(int milliseconds);
    void drawHorse(int lane);
    void drawConsole(double seconds, bool initial = false);
    void message(const std::string& text);

    // Low-level library API: caller holds the state mutex for get/set.
    void lockState();
    void unlockState();
    RaceState getStateUnlocked() const;
    void setStateUnlocked(const RaceState& state);
    void lockConsole();
    void unlockConsole();
private:
    void map(const std::string& name, bool create);
    void cleanup();
    void writeConsole(const std::string& text);
    int fd_ = -1;
    int consoleFd_ = -1;
    SharedBlock* block_ = nullptr;
    bool owner_ = false;
    std::string path_;
};
