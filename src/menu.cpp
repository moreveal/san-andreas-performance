#include "gain_meter.h"
#include "menu_mouse.h"
#include "features.h"
#include "menu.h"
#include "performance_mode.h"
#include <d3d9.h>
#include <imgui.h>
#include <backends/imgui_impl_dx9.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace sap_menu
{
namespace
{
float fps{}, scale{};
ImGuiContext* context{};
ImFont *regular{}, *bold{}, *large{};
bool dragging{}, wasOpen{}, pressed{}, ignoreHeld{};
ImVec2 position{-1, -1}, offset{};
constexpr unsigned capacity = 160;
float graph[capacity]{};
unsigned head{}, points{}, page{};
#ifndef SAP_PROFILE
GainMeter gain;
ULONGLONG sampledAt{};
struct Scene
{
    D3DMATRIX view{}, projection{};
    DWORD width{}, height{};
    int nearby{}, distant{};
} anchor;

void SampleGain(IDirect3DDevice9& device, const D3DVIEWPORT9& vp)
{
    const auto tick = GetTickCount64();
    if (!points || tick - sampledAt < 125) return;
    sampledAt = tick;
    Scene scene{};
    scene.width = vp.Width;
    scene.height = vp.Height;
#ifndef SAP_MENU_TEST
    scene.nearby = *reinterpret_cast<const int*>(0xB76844);
    scene.distant = *reinterpret_cast<const int*>(0xB76840);
#endif
    if (FAILED(device.GetTransform(D3DTS_VIEW, &scene.view)) ||
        FAILED(device.GetTransform(D3DTS_PROJECTION, &scene.projection)) ||
        scene.nearby < 0 || scene.nearby > 65535 || scene.distant < 0 || scene.distant > 65535)
    {
        gain = {};
        return;
    }
    const bool same = scene.width == anchor.width && scene.height == anchor.height &&
        std::abs(scene.nearby - anchor.nearby) <= 3 && std::abs(scene.distant - anchor.distant) <= 3 &&
        !std::memcmp(&scene.view, &anchor.view, sizeof(scene.view)) &&
        !std::memcmp(&scene.projection, &anchor.projection, sizeof(scene.projection));
    const auto now = GetTickCount64();
    const bool reset = !same || !gain.started || now - gain.started > 15000;
    gain.Sample(performance::IsEnabled(), fps, now, same);
    if (reset) anchor = scene;
}
#endif

void SyncCursor()
{
    if (open == wasOpen) return;
    dragging = pressed = false;
    ignoreHeld = open && GetAsyncKeyState(VK_LBUTTON) < 0;
    wasOpen = open;
#ifndef SAP_PROFILE
    gain = {};
    sampledAt = GetTickCount64();
#endif
#ifndef SAP_MENU_TEST
    if (open)
        menu_mouse::Start();
    else
        menu_mouse::Stop();
#endif
}

void Mouse(ImGuiIO& io)
{
#ifdef SAP_MENU_TEST
    io.AddMousePosEvent(testX, testY);
    io.AddMouseButtonEvent(0, testDown);
#else
    const auto pointer = menu_mouse::Read(io.DisplaySize.x, io.DisplaySize.y, io.MouseDrawCursor);
    io.AddMousePosEvent(pointer.x, pointer.y);
    const bool held = GetAsyncKeyState(VK_LBUTTON) < 0;
    if (!held) ignoreHeld = false;
    io.AddMouseButtonEvent(0, held && !ignoreHeld);
#endif
}

void LoadFonts(float next)
{
    auto& io = ImGui::GetIO();
    scale = next;
    io.Fonts->Clear();
    char windows[MAX_PATH]{};
    const auto length = GetWindowsDirectoryA(windows, MAX_PATH);
    static const ImWchar ranges[]{32, 126, 0x401, 0x401, 0x410, 0x44f, 0x451, 0x451, 0};
    const auto load = [&](const char* name, float size) -> ImFont* {
        char file[MAX_PATH]{};
        if (!length || length > MAX_PATH - 40)
            return nullptr;
        sprintf_s(file, "%s\\Fonts\\%s.ttf", windows, name);
        if (GetFileAttributesA(file) == INVALID_FILE_ATTRIBUTES)
            return nullptr;
        ImFontConfig cfg{};
        cfg.OversampleH = 2;
        return io.Fonts->AddFontFromFileTTF(file, std::round(size * scale), &cfg, ranges);
    };
    regular = load("segoeui", 15);
    if (!regular)
        regular = load("arial", 15);
    if (!regular)
        regular = io.Fonts->AddFontDefault();
    bold = load("seguisb", 16);
    large = load("seguisb", 31);
    if (!bold) bold = regular;
    if (!large) large = regular;
    io.FontDefault = regular;
    io.ConfigInputTrickleEventQueue = false;
    ImGui::GetStyle().MouseCursorScale = scale;
    position = {-1, -1};
}

bool russian{};
wchar_t iniPath[MAX_PATH]{};
bool saveFailed{};

void SelectLanguage(bool ru)
{
    russian = ru;
    saveFailed = iniPath[0] && !WritePrivateProfileStringW(L"Menu", L"Language", ru ? L"ru" : L"en", iniPath);
}

void Panel()
{
#ifdef SAP_PROFILE
    using namespace features;
    constexpr const char* namesRu[] = {
        "Ресурсы RenderWare", "Ближняя геометрия", "Дальние объекты (LOD)", "Прозрачные объекты",
        "Пакеты геометрии", "Повтор пакетов", "Ранний повтор", "Освещение вершин",
        "Рёбра теней", "Потоки для теней", "Тени за один проход", "Непрозрачные объёмы",
        "Пакетная отрисовка теней", "Статические тени", "Трава на GPU", "Частота дождя",
        "Поиск столкновений", "Уточнение контактов", "Кэш контактов", "Границы объектов",
        "Пересечение лучей", "Поворот объектов", "Сканирование мира", "Поиск пешеходов",
        "Кэш текста SA-MP", "Крепления SA-MP", "Порядок объектов SA-MP", "Сортировка прозрачности",
        "Ссылки на пешеходов", "Обработка звука", "Очередь вывода D3D9", "Мышь GTA"
    };
    static_assert(IM_ARRAYSIZE(namesRu)==Count);
    constexpr const char* tipsRu[] = {
        "Отслеживает изменения геометрии и текстур для безопасного кэширования.",
        "Группирует видимые объекты для отрисовки.",
        "Повторно использует подготовленные модели на дальнем плане.",
        "Сохраняет порядок при группировке прозрачных объектов.",
        "Объединяет совместимые команды отрисовки. Возможна проверка команд D3D9.",
        "Повторно отправляет готовые команды на видеокарту.",
        "Пропускает повторную подготовку неизменившейся геометрии.",
        "Ускоряет смешивание дневного и ночного освещения.",
        "Находит общие рёбра при построении объёмов теней.",
        "Распределяет подготовку теней между рабочими потоками.",
        "Рисует обе стороны объёма тени за один проход.",
        "Убирает лишние переключения состояния при отрисовке теней.",
        "Объединяет несколько объёмов теней в одну отправку.",
        "Ускоряет поиск свободного места для статической тени.",
        "Переносит обработку густой травы в вершинный шейдер.",
        "Сохраняет штатную частоту появления капель при высоком FPS.",
        "Отбрасывает лишние проверки геометрии при столкновениях.",
        "Группирует проверки контактов для сложных моделей.",
        "Использует результаты подготовки предыдущих контактов.",
        "Повторно использует центр границ неподвижного объекта.",
        "Сокращает число треугольников при проверке пересечения с лучом.",
        "Запоминает синус и косинус угла поворота.",
        "Очищает метки сканирования мира в нескольких потоках.",
        "Ускоряет поиск ближайших пешеходов в плотных группах.",
        "Запоминает размеры и расположение символов повторяющихся надписей.",
        "Ускоряет поиск владельца прикреплённого объекта.",
        "Сортирует объекты SA-MP по расстоянию с сохранением порядка.",
        "Ускоряет вставку в очередь прозрачных объектов.",
        "Ускоряет обработку ссылок при поиске пешеходов.",
        "Встроенный аудиомодуль уступает место внешнему AudioRuntime.",
        "Фоновый вывод кадров для совместимых оконных устройств D3D9.",
        "Меню читает мышь через Windows. Игровая чувствительность не применяется."
    };
    static_assert(IM_ARRAYSIZE(tipsRu)==Count);
    constexpr const char* tabsRu[] = {"Мир", "Эффекты", "Физика", "Система"};
    constexpr const char* statesRu[] = {"Не подключено","Подключено","Сработало","Выключено",
                                       "Ожидание","Заблокировано","Внешний мод","Остановлено"};
    constexpr const char* namesEn[] = {
        "RenderWare resources", "Nearby geometry", "Distant objects (LOD)", "Transparent objects",
        "Geometry packets", "Packet replay", "Early replay", "Vertex lighting",
        "Shadow edges", "Shadow workers", "Single-pass shadows", "Opaque volumes",
        "Shadow batching", "Static shadows", "GPU grass", "Rain rate",
        "Collision search", "Contact refinement", "Contact cache", "Object bounds",
        "Ray intersections", "Object rotation", "World scan", "Pedestrian search",
        "SA-MP text cache", "SA-MP attachments", "SA-MP object order", "Transparency sorting",
        "Pedestrian references", "Audio processing", "D3D9 presentation", "GTA mouse"
    };
    constexpr const char* tipsEn[] = {
        "Tracks geometry and texture changes to invalidate cached data.",
        "Groups visible objects for rendering.",
        "Reuses prepared models in the distance.",
        "Preserves draw order when grouping transparent objects.",
        "Batches compatible draws. May verify D3D9 commands before reuse.",
        "Submits prepared commands to the GPU again.",
        "Skips repeated preparation of unchanged geometry.",
        "Blends day and night vertex lighting faster.",
        "Finds shared edges when building shadow volumes.",
        "Distributes shadow preparation across worker threads.",
        "Draws both sides of each shadow volume in one pass.",
        "Avoids redundant state changes when drawing shadows.",
        "Submits multiple shadow volumes together.",
        "Finds an available static shadow slot faster.",
        "Moves dense grass processing to a vertex shader.",
        "Keeps the original rain emission rate at high FPS.",
        "Skips unnecessary collision geometry checks.",
        "Groups contact tests for complex models.",
        "Reuses previous contact preparation.",
        "Reuses the bounding centre of stationary objects.",
        "Tests fewer triangles for ray intersections.",
        "Caches the sine and cosine of rotation angles.",
        "Clears world scan markers across multiple threads.",
        "Finds nearby pedestrians faster in crowds.",
        "Caches glyph sizes and positions for repeated text.",
        "Finds the owner of an attached object faster.",
        "Sorts SA-MP objects by distance with stable ordering.",
        "Speeds up insertion into the transparency queue.",
        "Processes references faster during pedestrian searches.",
        "The built-in audio module yields to external AudioRuntime.",
        "Asynchronous presentation for compatible windowed D3D9 devices.",
        "Uses Windows mouse input independently of game sensitivity."
    };
    constexpr const char* tabsEn[] = {"World", "Effects", "Physics", "System"};
    constexpr const char* statesEn[] = {"Missing","Installed","Used","Disabled",
                                        "Waiting","Blocked","External mod","Stopped"};
    static_assert(IM_ARRAYSIZE(namesEn)==Count && IM_ARRAYSIZE(tipsEn)==Count);
    static_assert(IM_ARRAYSIZE(statesEn)==IM_ARRAYSIZE(statesRu) && IM_ARRAYSIZE(tabsEn)==IM_ARRAYSIZE(tabsRu));
    const auto* names = russian ? namesRu : namesEn;
    const auto* tips = russian ? tipsRu : tipsEn;
    const auto* tabs = russian ? tabsRu : tabsEn;
    const auto* stateLabels = russian ? statesRu : statesEn;
#endif
    const auto tr = [](const char* ru, const char* en) { return russian ? ru : en; };
    const auto& io=ImGui::GetIO();
    const float s=scale;
    constexpr float w=432, languages=302;
#ifdef SAP_PROFILE
    static bool expanded=false;
    const float h=expanded?502.f:192.f;
#else
    constexpr float h=176;
#endif
    const auto mouse=io.MousePos;
    const bool down=io.MouseDown[0], click=down && !pressed;
    pressed=down;
    if (position.x < 0) position={(io.DisplaySize.x-w*s)/2,(io.DisplaySize.y-h*s)/2};
    const auto hit=[&](float x,float y,float width,float height) {
        const float u=(mouse.x-position.x)/s, v=(mouse.y-position.y)/s;
        return u>=x && u<x+width && v>=y && v<y+height;
    };
    if (click && hit(0,0,languages-6,40))
    {
        dragging=true;
        offset={mouse.x-position.x,mouse.y-position.y};
    }
    if (!down) dragging=false;
    if (dragging) position={mouse.x-offset.x,mouse.y-offset.y};
    position.x=std::clamp(position.x,0.f,std::max(0.f,io.DisplaySize.x-w*s));
    position.y=std::clamp(position.y,0.f,std::max(0.f,io.DisplaySize.y-h*s));
    auto* d=ImGui::GetForegroundDrawList();
    const auto pt=[&](float x,float y){return ImVec2(std::round(position.x+x*s),std::round(position.y+y*s));};
    constexpr auto fg=IM_COL32(241,246,253,255), muted=IM_COL32(163,180,201,255);
    constexpr auto mint=IM_COL32(89,233,189,255), amber=IM_COL32(255,195,100,255);
    constexpr auto edge=IM_COL32(48,61,79,255), card=IM_COL32(25,34,49,255), blue=IM_COL32(137,188,255,255);
    const auto box=[&](float x,float y,float x2,float y2,ImU32 c,float r=0){d->AddRectFilled(pt(x,y),pt(x2,y2),c,r*s);};
    const auto text=[&](float x,float y,const char* str,ImFont* f,ImU32 c){d->AddText(f,f->FontSize,pt(x,y),c,str);};
    const auto width=[&](const char* str,ImFont* f){return f->CalcTextSizeA(f->FontSize,FLT_MAX,0,str).x/s;};
    const auto right=[&](float x,float y,const char* str,ImU32 c){text(x-width(str,regular),y,str,regular,c);};
    box(0,0,w,h,IM_COL32(13,20,28,249),10);
    d->AddRect(pt(0,0),pt(w,h),edge,10*s);
    text(16,10,"SAP",bold,mint);
    text(61,11,"San Andreas Performance",regular,fg);
#ifdef SAP_PROFILE
    text(246,11,"DEV",regular,amber);
#endif
    for (int i=0;i<2;++i)
    {
        const float x=languages+38.f*i;
        const bool over=hit(x,4,38,32);
        if(over && click) SelectLanguage(i==0);
        text(x+9,11,i?"EN":"RU",regular,russian==(i==0)?mint:over?fg:muted);
    }
#ifdef SAP_MENU_TEST
    testRussian = russian;
    testLeft = position.x;
    testTop = position.y;
    testScale = s;
#endif
    const bool close=hit(390,2,40,36);
    d->AddLine(pt(404,15),pt(414,25),close?fg:muted,1.5f*s);
    d->AddLine(pt(414,25),pt(404,15),close?fg:muted,1.5f*s);
    if(close && click) { open=false; SyncCursor(); }
    const bool active=performance::IsEnabled();
    char str[256]{};
    box(16,39,416,40,edge);
    if(fps>0) sprintf_s(str,"%.0f",fps); else sprintf_s(str,"--");
    text(16,46,str,large,fg);
    text(22+width(str,large),59,"FPS",regular,mint);
    if(fps>0)
    {
        sprintf_s(str,tr("%.2f мс / кадр","%.2f ms / frame"),1000.f/fps);
        text(17,82,str,regular,muted);
    }
    float peak=1;
    for(unsigned i=0;i<points;++i) peak=std::max(peak,graph[i]);
    for(float y : {54.f,76.f,98.f}) box(155,y,415,y+1,edge);
    for(unsigned i=0;i<points;++i)
    {
        const float x=415-260.f*(points-1-i)/(capacity-1);
        const float y=98-44*graph[(head+capacity-points+i)%capacity]/peak;
        d->PathLineTo(pt(x,y));
    }
    if(points>1) d->PathStroke(mint,0,1.5f*s);
    else d->PathClear();
    const bool hover=hit(8,109,416,38);
    if(hover) box(8,109,424,147,card,6);
    text(16,118,tr("Оптимизации","Optimizations"),bold,fg);
    box(380,119,416,137,active?mint:muted,9);
    d->AddCircleFilled(pt(active?407.f:389.f,128),7*s,card);
    if(click && hover) toggleRequested=true;
#ifndef SAP_PROFILE
    const auto on=gain.modes[1].Rate(), off=gain.modes[0].Rate();
    text(16,149,tr("Изменение FPS","FPS change"),regular,muted);
    if(on && off)
    {
        sprintf_s(str,"%+.1f%%",(on/off-1)*100);
        right(416,149,str,on>=off?mint:amber);
    }
    else right(416,149,gain.modes[active].Rate()?tr("Переключите для сравнения","Switch to compare"):
               tr("Замер...","Measuring..."),blue);
#else
    const bool recordHover=hit(10,149,180,36);
    if(click && recordHover) recording.store(!recording.load());
    const bool rec=recording.load();
    const int status=logging.load();
    d->AddCircleFilled(pt(22,166),5*s,rec?IM_COL32(255,98,98,255):muted);
    text(36,157,rec?tr("Остановить","Stop recording"):tr("Начать запись","Start recording"),regular,recordHover?mint:fg);
    if(status<0) text(195,157,tr("Ошибка CSV","CSV error"),regular,amber);
    else if(status==2) text(195,157,"%TEMP%",regular,amber);
    else if(status==1) text(195,157,rec?"CSV":tr("Сохранено","Saved"),regular,muted);
    const bool details=hit(292,149,132,36);
    right(416,157,expanded?tr("Свернуть  -","Collapse  -"):tr("Диагностика  +","Diagnostics  +"),details?fg:mint);
    if(details && click) { expanded=!expanded; return; }
    if(!expanded) return;
    box(16,191,416,192,edge);
    for(unsigned i=0;i<4;++i)
    {
        const float x=16+100.f*i;
        const bool over=hit(x,193,100,34);
        if(over && click) page=i;
        if(page==i) box(x,225,x+100,227,mint);
        text(x+(100-width(tabs[i],bold))/2,201,tabs[i],bold,page==i?mint:over?fg:muted);
    }
#ifdef SAP_MENU_TEST
    testPage = page;
#endif
    unsigned hovered=Count;
    for(unsigned i=0;i<8;++i)
    {
        const unsigned id=page*8+i;
        const auto feature=static_cast<Id>(id);
        const auto state=Get(feature);
        const bool canToggle=(switches & Bit(feature)) && (state==Installed || state==Used || !Allowed(feature));
        const float y=231+27.f*i;
        if(hit(10,y,412,27))
        {
            hovered=id;
            if(click && canToggle) Toggle(feature);
            box(10,y,422,y+27,card,6);
        }
        if(i) d->AddLine(pt(16,y),pt(416,y),edge);
        text(16,y+5,names[id],regular,fg);
        const auto st=Allowed(feature)?state:Disabled;
        const auto color=st==Used?mint:st==Installed?blue:st==Missing||st==Unavailable?amber:muted;
        right(416,y+5,stateLabels[st],color);
        const float mark=406-width(stateLabels[st],regular);
        if(canToggle)
        {
            box(mark-14,y+7,mark+3,y+20,Allowed(feature)?mint:muted,6);
            d->AddCircleFilled(pt(mark-(Allowed(feature)?3.f:8.f),y+13.5f),4*s,card);
        }
        else d->AddCircleFilled(pt(mark,y+14),3*s,color);
    }
    box(16,452,416,453,edge);
    const auto hint=[&](const char* tip) {
        d->AddText(regular,regular->FontSize,pt(16,459),muted,tip,nullptr,400*s);
    };
    if(recordHover && filename[0]) { hint(filename); return; }
    if (hovered==Assets && chainReady)
    {
        hint(tr("RpGeometryLock: предыдущий обработчик сохранён.",
                       "RpGeometryLock: the previous handler remains in the call chain."));
        return;
    }
    if (hovered==Early && Get(Early)==External)
    {
        sprintf_s(str,tr("Код изменён по адресу 0x%08X. Вызовы игры сохранены.",
                         "Code changed at 0x%08X. Native callbacks stay active."),earlyChanged.load());
        hint(str);
        return;
    }
    if (hovered==Packets && meshReuse.load(std::memory_order_relaxed))
    {
        hint(tr("Кэш геометрии: повторное использование подтверждено.",
                       "Geometry cache: decoded mesh reuse confirmed."));
        return;
    }
    if (hovered>=Alpha && hovered<=Early && Get(Packets)==Disabled)
    {
        hint(tr("Эксперимент D3D9: [World] PacketRenderer=1. Нужен перезапуск.",
                       "D3D9 experiment: set [World] PacketRenderer=1 and restart."));
        return;
    }
    if (hovered!=Count)
    {
        const auto* tip=hovered!=Count?tips[hovered]:tr("Подтверждено: выполнение отмечено хотя бы один раз за сеанс.","Used means the optimization ran at least once this session.");
        hint(tip);
        return;
    }
    if(page==3 && (matrixReady || bonesReady))
    {
        const auto label = [&](bool installed, bool used) {
            return stateLabels[used ? Used : installed ? Installed : Missing];
        };
        sprintf_s(str,tr("Матрицы: %s    Кости: %s","Matrices: %s    Bones: %s"),
                  label(matrixReady,matrixUsed.load()),label(bonesReady,bonesUsed.load()));
        text(16,462,str,regular,fg);
        return;
    }
    if(saveFailed) text(16,462,tr("Язык выбран только для сеанса","Language changed for this session only"),regular,amber);
    else if(!active) text(16,462,tr("SAP выключен. Статусы показаны за сеанс.","SAP off. Status covers this session."),regular,amber);
    else if(page==0 && !std::strcmp(world,"verified_commands"))
    {
        if (region) sprintf_s(str,tr("Проверка команд D3D9  /  RW 0x%06X","D3D9 verification  /  RW 0x%06X"),region);
        else sprintf_s(str,tr("Проверка команд D3D9","D3D9 verification"));
        text(16,462,str,regular,amber);
    }
    else if(page==0 && !std::strcmp(world,"asset_hooks"))
    {
        if(region) sprintf_s(str,tr("Проверка ресурсов (0x%06X)","Resource check (0x%06X)"),region);
        else sprintf_s(str,tr("Без ресурсов мира пакеты недоступны","Missing world resources for packets"));
        text(16,462,str,regular,amber);
    }
    else if(page==0 && region)
    {
        sprintf_s(str,tr("Проверка рендера: 0x%06X","Render check 0x%06X"),region);
        text(16,462,str,regular,amber);
    }
    else text(16,462,tr("Наведите курсор на строку для пояснения","Hover over a row for details"),regular,muted);
#endif
}

} // namespace

bool UseRussian(const wchar_t* language, unsigned short locale) noexcept
{
    if (!_wcsicmp(language, L"ru")) return true;
    if (!_wcsicmp(language, L"en")) return false;
    return PRIMARYLANGID(locale) == LANG_RUSSIAN;
}

void Configure(void* module) noexcept
{
    const DWORD n = GetModuleFileNameW(static_cast<HMODULE>(module), iniPath, MAX_PATH);
    wchar_t language[16]{};
    if (n >= 4 && n < MAX_PATH && !_wcsicmp(iniPath+n-4, L".asi"))
    {
        wcscpy_s(iniPath+n-4, 5, L".ini");
        GetPrivateProfileStringW(L"Menu", L"Language", L"auto", language, 16, iniPath);
    }
    else iniPath[0]=0;
    russian = UseRussian(language, GetUserDefaultUILanguage());
}

namespace
{
constexpr unsigned ring = 512;
ULONGLONG timestamps[ring]{}, plotted{};
unsigned oldest{}, frames{};
}

void PollInput() noexcept
{
    SyncCursor();
    if (!performance::InForeground())
    {
        plotted = oldest = frames = head = points = 0;
        fps = 0;
#ifndef SAP_PROFILE
        gain = {};
#endif
    }
}

void GameFrameShown() noexcept
{
    if (!performance::InForeground()) return;
#ifdef SAP_MENU_TEST
    const auto now = testClock * 1000;
#else
    using namespace std::chrono;
    const auto now = static_cast<ULONGLONG>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
#endif
    // Keep the interval crossing the window edge, including a long frame.
    while (frames == ring || (frames > 1 && now - timestamps[(oldest+1)%ring] >= 100000))
    {
        oldest = (oldest+1)%ring;
        --frames;
    }
    timestamps[(oldest+frames)%ring] = now;
    ++frames;
    if (now == timestamps[oldest]) return;
    fps = 1e6f * (frames-1) / static_cast<float>(now - timestamps[oldest]);
#ifdef SAP_MENU_TEST
    testRate = fps;
#endif
    if (now - plotted >= 25000)
    {
        graph[head] = fps;
        head = (head + 1) % capacity;
        points = std::min(points + 1, capacity);
        plotted = now;
    }
}

void Draw(IDirect3DDevice9* device) noexcept
{
    D3DVIEWPORT9 vp{};
    if (!open || !device || FAILED(device->GetViewport(&vp)) || !vp.Width || !vp.Height)
        return;
#ifndef SAP_PROFILE
    SampleGain(*device, vp);
#endif
    auto* previous = ImGui::GetCurrentContext();
    if (!context)
    {
        context = ImGui::CreateContext();
        ImGui::SetCurrentContext(context);
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().LogFilename = nullptr;
    }
    ImGui::SetCurrentContext(context);
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(vp.Width), static_cast<float>(vp.Height));
    const float nextScale = std::clamp(std::min(vp.Width / 1440.f, vp.Height / 960.f), 0.85f, 1.5f);
    if (nextScale != scale)
        LoadFonts(nextScale);
    Mouse(io);
    // RenderWare may still own an open scene here. Only close a scene we opened.
    const HRESULT scene = device->BeginScene();
    if (SUCCEEDED(scene) || scene == D3DERR_INVALIDCALL)
    {
        if (ImGui_ImplDX9_Init(device))
        {
            if (ImGui_ImplDX9_CreateDeviceObjects())
            {
                ImGui_ImplDX9_NewFrame();
                ImGui::NewFrame();
                Panel();
                ImGui::Render();
                ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
            }
            // Keep no DEFAULT-pool objects across Reset. Only pay this cost with the menu open.
            ImGui_ImplDX9_Shutdown();
        }
        if (SUCCEEDED(scene))
            device->EndScene();
    }
    ImGui::SetCurrentContext(previous);
}
} // namespace sap_menu
