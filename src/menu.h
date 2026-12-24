#pragma once
#include <atomic>
#include "gain_meter.h"
struct IDirect3DDevice9;
namespace sap_menu
{
inline GainMeter gain;
inline GainMeter::MenuProbe probe;
inline GainMeter::Scene currentScene;
inline bool toggleRequested{}, ready{}, open{}, packets{};
inline unsigned region{};
inline bool matrixReady{}, bonesReady{}, chainReady{};
inline std::atomic<unsigned> earlyChanged{};
inline std::atomic<bool> matrixUsed{}, bonesUsed{}, meshReuse{};
inline const char* world = "not_installed";
#ifdef SAP_PROFILE
inline std::atomic<bool> recording{};
inline std::atomic<int> logging{};
inline char filename[80]{};
#endif
#ifdef SAP_MENU_TEST
inline float testX{}, testY{}, testLeft{}, testTop{}, testScale{};
inline bool testDown{};
inline unsigned long long testClock{};
inline float testRate{};
inline unsigned testPage{};
#ifdef SAP_PROFILE
void TestLaunch(const wchar_t* file);
#endif
inline bool testRussian{};
#endif
bool UseRussian(const wchar_t* language, unsigned short locale) noexcept;
void Configure(void* module) noexcept;
void PollInput() noexcept;
// Count game submissions separately from any future generated presentations.
void GameFrameShown() noexcept;
void Draw(IDirect3DDevice9* device) noexcept;
}
