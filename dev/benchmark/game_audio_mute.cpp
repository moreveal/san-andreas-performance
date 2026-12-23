#include "game_audio_mute.h"

#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <new>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace sap_benchmark
{
namespace
{
struct FreeTaskMemory
{
    void operator()(wchar_t* value) const noexcept { CoTaskMemFree(value); }
};
using TaskString = std::unique_ptr<wchar_t, FreeTaskMemory>;

bool ExclusiveOwner(IAudioSessionControl2& control, DWORD processId) noexcept
{
    DWORD owner{};
    // S_OK is deliberate. AUDCLNT_S_NO_SINGLE_PROCESS is a success code
    // for a shared session and must not qualify as process-specific.
    return control.GetProcessId(&owner) == S_OK && owner == processId &&
           control.IsSystemSoundsSession() == S_FALSE;
}

TaskString SessionIdentity(IAudioSessionControl2& control) noexcept
{
    wchar_t* identity{};
    if (FAILED(control.GetSessionInstanceIdentifier(&identity)))
    {
        CoTaskMemFree(identity);
        return {};
    }
    return TaskString(identity);
}

struct Session
{
    std::wstring endpoint, identity;
    ComPtr<IAudioSessionControl2> control;
    ComPtr<ISimpleAudioVolume> volume;
    BOOL originalMute{};
    bool changed{}, matchedMuted{};
};
} // namespace

struct ProcessAudioMute::State : std::enable_shared_from_this<State>
{
    class Notification final : public IAudioSessionNotification
    {
    public:
        Notification(std::weak_ptr<State> owner, const wchar_t* endpoint)
            : owner_(std::move(owner)), endpoint_(endpoint) {}

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** object) override
        {
            if (!object) return E_POINTER;
            *object = nullptr;
            if (id != __uuidof(IUnknown) && id != __uuidof(IAudioSessionNotification)) return E_NOINTERFACE;
            *object = static_cast<IAudioSessionNotification*>(this);
            AddRef();
            return S_OK;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
        ULONG STDMETHODCALLTYPE Release() override
        {
            const auto remaining = --refs_;
            if (!remaining) delete this;
            return remaining;
        }
        HRESULT STDMETHODCALLTYPE OnSessionCreated(IAudioSessionControl* session) override
        {
            try
            {
                if (auto owner = owner_.lock(); owner && session)
                    owner->MuteSession(*session, endpoint_.c_str(), true);
            }
            catch (...) {}
            return S_OK;
        }
    private:
        std::atomic<ULONG> refs_{1};
        std::weak_ptr<State> owner_;
        std::wstring endpoint_;
    };

    struct Subscription
    {
        std::wstring endpoint;
        ComPtr<IAudioSessionManager2> manager;
        ComPtr<IAudioSessionNotification> notification;
    };

    DWORD processId{}, thread{};
    HANDLE process{};
    bool initialized{};
    std::atomic<bool> restored{};
    ComPtr<IMMDeviceEnumerator> devices;
    std::mutex sessionMutex;
    std::vector<Session> sessions;
    std::vector<Subscription> subscriptions;
    ULONGLONG nextPoll{};
    bool lastPoll{};

    explicit State(DWORD pid) noexcept : processId(pid), thread(GetCurrentThreadId())
    {
        if (!pid)
            return;
        process = OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (!process)
            return;
        const auto result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        initialized = SUCCEEDED(result);
        // Existing STA initialization permits synchronous COM enumeration.
        if (!initialized && result != RPC_E_CHANGED_MODE)
            return;
        CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                         IID_PPV_ARGS(devices.ReleaseAndGetAddressOf()));
    }

    bool Alive() const noexcept
    {
        return process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
    }

    void Close() noexcept
    {
        // Release all COM interfaces before balancing our COM initialization.
        Restore();
        const std::lock_guard lock(sessionMutex);
        sessions.clear();
        devices.Reset();
        if (initialized)
            CoUninitialize();
        initialized = false;
        if (process)
            CloseHandle(process);
        process = nullptr;
    }

    void Restore() noexcept
    {
        if (thread != GetCurrentThreadId() || restored.exchange(true))
            return;
        // Never unregister while holding the session lock: notification
        // callbacks use a nonblocking try-lock and may still be in flight.
        for (auto& subscription : subscriptions)
            subscription.manager->UnregisterSessionNotification(subscription.notification.Get());
        subscriptions.clear();
        const std::lock_guard lock(sessionMutex);
        for (auto& session : sessions)
        {
            if (!session.changed || session.originalMute || !ExclusiveOwner(*session.control.Get(), processId))
                continue;
            const auto identity = SessionIdentity(*session.control.Get());
            if (identity && session.identity == identity.get())
                session.volume->SetMute(FALSE, nullptr);
        }
    }

    bool MuteSession(IAudioSessionControl& base, const wchar_t* endpoint, bool notification = false)
    {
        ComPtr<IAudioSessionControl2> control;
        if (FAILED(base.QueryInterface(IID_PPV_ARGS(control.ReleaseAndGetAddressOf()))) ||
            !ExclusiveOwner(*control.Get(), processId))
            return true;
        std::unique_lock lock(sessionMutex, std::defer_lock);
        if (notification)
        {
            if (!lock.try_lock()) return false;
        }
        else
            lock.lock();
        if (restored.load() || !Alive())
            return false;
        AudioSessionState status{};
        if (FAILED(control->GetState(&status)))
            return false;
        if (status == AudioSessionStateExpired)
            return true;
        const auto identity = SessionIdentity(*control.Get());
        if (!identity || !*identity)
            return false;
        auto found = std::find_if(sessions.begin(), sessions.end(), [&](const Session& session) {
            return session.endpoint == endpoint && session.identity == identity.get();
        });
        if (found == sessions.end())
        {
            ComPtr<ISimpleAudioVolume> volume;
            BOOL muted{};
            if (FAILED(base.QueryInterface(IID_PPV_ARGS(volume.ReleaseAndGetAddressOf()))) ||
                FAILED(volume->GetMute(&muted)))
                return false;
            sessions.push_back({endpoint, identity.get(), control, volume, muted});
            found = std::prev(sessions.end());
        }
        // Reconfirm ownership before touching even an already known session.
        if (!Alive() || !ExclusiveOwner(*control.Get(), processId))
            return false;
        BOOL muted{};
        if (FAILED(found->volume->GetMute(&muted)))
            return false;
        if (!muted)
        {
            if (FAILED(found->volume->SetMute(TRUE, nullptr)))
                return false;
            found->changed = true;
        }
        found->matchedMuted = true;
        return true;
    }

    bool MuteEndpoint(IMMDevice& endpoint, bool& notificationsReady)
    {
        wchar_t* rawIdentity{};
        if (FAILED(endpoint.GetId(&rawIdentity)))
        {
            CoTaskMemFree(rawIdentity);
            return false;
        }
        const TaskString identity(rawIdentity);
        if (!identity)
            return false;
        ComPtr<IAudioSessionManager2> manager;
        if (FAILED(endpoint.Activate(__uuidof(IAudioSessionManager2), CLSCTX_INPROC_SERVER, nullptr,
                                    reinterpret_cast<void**>(manager.ReleaseAndGetAddressOf()))))
            return false;
        // The launcher apartment is MTA only if its initialization
        // succeeded. Existing STA callers retain synchronous polling.
        auto subscribed = std::find_if(subscriptions.begin(), subscriptions.end(),
            [&](const Subscription& subscription) { return subscription.endpoint == identity.get(); });
        if (initialized && subscribed == subscriptions.end())
        {
            ComPtr<IAudioSessionNotification> callback;
            callback.Attach(new Notification(weak_from_this(), identity.get()));
            subscriptions.push_back({identity.get(), manager, callback});
            if (FAILED(manager->RegisterSessionNotification(callback.Get())))
            {
                subscriptions.pop_back();
                notificationsReady = false;
            }
        }
        else if (!initialized)
            notificationsReady = false;
        ComPtr<IAudioSessionEnumerator> current;
        if (FAILED(manager->GetSessionEnumerator(current.ReleaseAndGetAddressOf())))
            return false;
        int count{};
        if (FAILED(current->GetCount(&count)))
            return false;
        bool success = true;
        for (int i = 0; i < count; ++i)
        {
            ComPtr<IAudioSessionControl> control;
            if (FAILED(current->GetSession(i, control.ReleaseAndGetAddressOf())) ||
                !MuteSession(*control.Get(), identity.get()))
                success = false;
        }
        return success;
    }

    bool Poll()
    {
        if (restored.load() || thread != GetCurrentThreadId() || !Alive() || !devices)
            return false;
        const auto now = GetTickCount64();
        if (now < nextPoll)
            return lastPoll;
        nextPoll = now + 50;
        lastPoll = false;
        ComPtr<IMMDeviceCollection> current;
        if (FAILED(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, current.ReleaseAndGetAddressOf())))
            return false;
        UINT count{};
        if (FAILED(current->GetCount(&count)))
            return false;
        bool success = true, notificationsReady = true;
        for (UINT i = 0; i < count; ++i)
        {
            ComPtr<IMMDevice> endpoint;
            if (FAILED(current->Item(i, endpoint.ReleaseAndGetAddressOf())) ||
                !MuteEndpoint(*endpoint.Get(), notificationsReady))
                success = false;
        }
        lastPoll = success;
        if (success && notificationsReady && count)
            nextPoll = now + 500;
        return success;
    }
};

ProcessAudioMute::ProcessAudioMute(DWORD processId) noexcept
{
    try { state_ = std::make_shared<State>(processId); }
    catch (...) { return; }
    Poll(); // Arm the active endpoint listeners before the caller resumes the game.
}
ProcessAudioMute::~ProcessAudioMute() noexcept
{
    if (state_)
        state_->Close();
}

bool ProcessAudioMute::Poll() noexcept
{
    if (!state_)
        return false;
    try { return state_->Poll(); }
    catch (...) { return false; }
}

unsigned ProcessAudioMute::MatchedSessions() const noexcept
{
    if (!state_)
        return 0;
    const std::lock_guard lock(state_->sessionMutex);
    return static_cast<unsigned>(std::count_if(state_->sessions.begin(), state_->sessions.end(),
        [](const Session& session) { return session.matchedMuted; }));
}

void ProcessAudioMute::Restore() noexcept
{
    if (state_)
        state_->Restore();
}
}
