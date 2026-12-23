#pragma once

#include <windows.h>
#include <memory>

namespace sap_benchmark
{
// Launcher-thread-only scoped mute for the isolated process. Poll promptly
// after launch and throughout its lifetime to discover new render sessions.
class ProcessAudioMute
{
public:
    explicit ProcessAudioMute(DWORD processId) noexcept;
    ~ProcessAudioMute() noexcept;
    ProcessAudioMute(const ProcessAudioMute&) = delete;
    ProcessAudioMute& operator=(const ProcessAudioMute&) = delete;

    // True means the enumeration completed. A process without sessions
    // yet is normal; MatchedSessions reports sessions observed and muted.
    bool Poll() noexcept;
    unsigned MatchedSessions() const noexcept;
    void Restore() noexcept;

private:
    struct State;
    std::shared_ptr<State> state_;
};
}
