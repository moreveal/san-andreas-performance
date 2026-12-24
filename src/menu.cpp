#include "gain_meter.h"
#include "menu_mouse.h"
#include "features.h"
#include "menu.h"
#include "performance_mode.h"
#include <d3d9.h>
#include <imgui.h>
#include <backends/imgui_impl_dx9.h>
#include <algorithm>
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
float graph[64]{};
unsigned head{}, points{}, page{};
#ifndef SAP_PROFILE
GainMeter gain;
unsigned sampledHead = 64;
struct Scene
{
    D3DMATRIX view{}, projection{};
    DWORD width{}, height{};
    int nearby{}, distant{};
} anchor;

void SampleGain(IDirect3DDevice9& device, const D3DVIEWPORT9& vp)
{
    if (!points || sampledHead == head) return;
    sampledHead = head;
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
    sampledHead = head;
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
    regular = load("segoeui", 17);
    if (!regular)
        regular = load("arial", 17);
    if (!regular)
        regular = io.Fonts->AddFontDefault();
    bold = load("seguisb", 18);
    large = load("seguisb", 36);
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
#ifdef SAP_PROFILE
    constexpr float w=692, h=492, languages=426;
#else
    constexpr float w=520, h=346, languages=362;
#endif
    const auto mouse=io.MousePos;
    const bool down=io.MouseDown[0], click=down && !pressed;
    pressed=down;
    if (position.x < 0) position={(io.DisplaySize.x-w*s)/2,(io.DisplaySize.y-h*s)/2};
    const auto hit=[&](float x,float y,float width,float height) {
        const float u=(mouse.x-position.x)/s, v=(mouse.y-position.y)/s;
        return u>=x && u<x+width && v>=y && v<y+height;
    };
    if (click && hit(0,0,languages-6,58))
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
    box(-3,0,w+3,h+6,IM_COL32(0,0,0,85),18);
    box(0,0,w,h,IM_COL32(13,19,30,255),15);
    d->AddRect(pt(0,0),pt(w,h),edge,15*s);
    for (int i=0;i<3;++i) box(23+7.f*i,32-5.f*i,27+7.f*i,40,mint,1.5f);
    text(55,18,"San Andreas Performance",bold,fg);
#ifdef SAP_PROFILE
    text(288,19,"DEV",regular,amber);
#endif
    constexpr float languageWidth=46;
    for (int i=0; i<2; ++i)
    {
        const float x=languages+(languageWidth+2)*i;
        const char* label=i==0?"RU":"EN";
        const bool over=hit(x,12,languageWidth,34), selected=russian==(i==0);
        if(selected || over) box(x,12,x+languageWidth,46,selected?IM_COL32(32,71,69,255):card,8);
        text(x+(languageWidth-width(label,regular))/2,19,label,regular,selected?mint:fg);
        if(over && click) SelectLanguage(i==0);
    }
#ifndef SAP_PROFILE
#ifdef SAP_MENU_TEST
    testRussian = russian;
#endif
    const bool close=hit(468,8,42,42);
    if(close) box(471,11,507,47,card,9);
    d->AddLine(pt(483,23),pt(495,35),close?fg:muted,1.6f*s);
    d->AddLine(pt(483,35),pt(495,23),close?fg:muted,1.6f*s);
    if(close && click) { open=false; SyncCursor(); }
    const bool active=performance::IsEnabled();
    box(18,60,502,259,card,12);
    char str[96]{};
    if(fps>0) sprintf_s(str,"%.0f",fps); else sprintf_s(str,"--");
    text(34,70,str,large,fg);
    text(41+width(str,large),87,"FPS",bold,mint);
    if(fps>0)
    {
        sprintf_s(str,tr("%.2f мс / кадр","%.2f ms / frame"),1000.f/fps);
        text(36,114,str,regular,muted);
    }
    const auto on=gain.modes[1].Rate(), off=gain.modes[0].Rate();
    right(484,76,tr("Изменение FPS","FPS change"),muted);
    if(on && off)
    {
        sprintf_s(str,"%+.1f%%",(on/off-1)*100);
        text(484-width(str,bold),107,str,bold,on>=off?mint:amber);
    }
    else if(gain.modes[active].Rate())
        right(484,108,tr("Переключите для сравнения","Switch to compare"),blue);
    else right(484,108,tr("Замер...","Measuring..."),blue);
    float peak=1;
    for(unsigned i=0;i<points;++i) peak=std::max(peak,graph[(head+63-i)%64]);
    for(int y : {152,184,216}) box(36,float(y),484,float(y+1),edge);
    const auto plot=[&](unsigned j){
        return pt(484-448.f*(points-1-j)/63,216-60*graph[(head+64-points+j)%64]/peak);
    };
    for(unsigned i=1;i<points;++i)
    {
        auto a=plot(i-1), b=plot(i);
        d->AddQuadFilled(a,b,{b.x,pt(0,216).y},{a.x,pt(0,216).y},IM_COL32(89,233,189,25));
        d->AddLine(a,b,mint,1.8f*s);
    }
    if(points) d->AddCircleFilled(plot(points-1),3*s,mint);
    text(36,224,tr("История FPS","FPS history"),regular,muted);
    right(484,224,tr("Сейчас","Now"),muted);
    const bool hover=hit(18,272,484,56);
    box(18,272,502,328,hover?edge:card,12);
    text(34,288,tr("Оптимизации","Optimizations"),bold,fg);
    box(435,287,485,313,active?mint:muted,13);
    d->AddCircleFilled(pt(active?472.f:448.f,300),10*s,IM_COL32(13,19,30,255));
    if(click && hover) toggleRequested=true;
#else
    right(624,19,"Ctrl+F12",muted);
    const bool close=hit(641,8,42,42);
    if(close) box(644,11,680,47,card,9);
    d->AddLine(pt(656,23),pt(668,35),close?fg:muted,1.6f*s);
    d->AddLine(pt(656,35),pt(668,23),close?fg:muted,1.6f*s);
    if(close && click) { open=false; SyncCursor(); }
    const bool active=performance::IsEnabled();
    const bool hover=hit(18,62,220,58);
    box(18,62,238,120,hover?edge:card,10);
    text(32,80,tr("Оптимизации","Optimizations"),bold,fg);
    box(176,79,222,103,active?mint:edge,12);
    d->AddCircleFilled(pt(active?210.f:188.f,91),9*s,active?IM_COL32(10,48,42,255):fg);
    if(click && hover) toggleRequested=true;
    box(18,132,238,306,card,10);
    char str[128]{};
    if(fps>0) sprintf_s(str,"%.0f",fps); else sprintf_s(str,"--");
    text(32,141,str,large,fg);
    text(39+width(str,large),158,"FPS",bold,mint);
    if(fps>0)
    {
        sprintf_s(str,tr("%.2f мс","%.2f ms"),1000.f/fps);
        right(223,158,str,muted);
    }
    for(float y : {200.f,230.f,260.f}) d->AddLine(pt(33,y),pt(223,y),edge);
    float peak=1;
    for(float value:graph) peak=std::max(peak,value);
    for(unsigned i=1;i<points;++i)
    {
        auto plot=[&](unsigned j){return pt(223-3.f*(points-1-j),260-58*graph[(head+64-points+j)%64]/peak);};
        d->AddLine(plot(i-1),plot(i),mint,1.8f*s);
    }
    text(32,273,tr("До 8 секунд","Up to 8 sec"),regular,muted);
    right(223,273,tr("Игра","Game"),mint);
    unsigned connected=0;
    for(unsigned i=0;i<Count;++i)
    {
        const auto st=Get(static_cast<Id>(i));
        connected+=st==Installed || st==Used;
    }
    box(18,318,238,431,card,10);
    text(32,330,tr("Подключено","Installed"),regular,muted);
    sprintf_s(str,"%u / %u",connected,Count);
    right(223,330,str,fg);
    box(32,359,223,365,edge,3);
    if(connected) box(32,359,32+191.f*connected/Count,365,mint,3);
    const bool recordHover=hit(26,375,204,46);
    if(click && recordHover) recording.store(!recording.load());
    const bool rec=recording.load();
    box(26,375,230,421,recordHover?edge:IM_COL32(16,24,36,255),8);
    d->AddCircleFilled(pt(43,398),5*s,rec?IM_COL32(255,98,98,255):mint);
    text(56,387,rec?tr("Остановить","Stop recording"):tr("Начать запись","Start recording"),bold,fg);
    box(254,62,674,105,card,10);
    for(unsigned i=0;i<4;++i)
    {
        const float x=258+103.f*i;
        const bool over=hit(x,66,103,35);
        if(over && click) page=i;
        if(page==i || over) box(x,66,x+103,101,page==i?IM_COL32(32,71,69,255):edge,7);
        text(x+(103-width(tabs[i],bold))/2,72,tabs[i],bold,page==i?mint:fg);
    }
#ifdef SAP_MENU_TEST
    testPage = page;
    testRussian = russian;
#endif
    unsigned hovered=Count;
    for(unsigned i=0;i<8;++i)
    {
        const unsigned id=page*8+i;
        const auto feature=static_cast<Id>(id);
        const auto state=Get(feature);
        const bool canToggle=(switches & Bit(feature)) && (state==Installed || state==Used || !Allowed(feature));
        const float y=115+39.f*i;
        if(hit(254,y,420,39))
        {
            hovered=id;
            if(click && canToggle) Toggle(feature);
            box(254,y,674,y+39,card,6);
        }
        if(i) d->AddLine(pt(263,y),pt(664,y),edge);
        text(263,y+9,names[id],regular,fg);
        const auto st=Allowed(feature)?state:Disabled;
        const auto color=st==Used?mint:st==Installed?blue:st==Missing||st==Unavailable?amber:muted;
        right(665,y+9,stateLabels[st],color);
        const float mark=655-width(stateLabels[st],regular);
        if(canToggle)
        {
            box(mark-14,y+13,mark+3,y+26,Allowed(feature)?mint:muted,6);
            d->AddCircleFilled(pt(mark-(Allowed(feature)?3.f:8.f),y+19.5f),4*s,card);
        }
        else d->AddCircleFilled(pt(mark,y+20),3*s,color);
    }
    d->AddLine(pt(20,442),pt(672,442),edge);
    if(recordHover)
    {
        text(22,456,tr("CSV в Документах / GTA San Andreas User Files / SAP",
                       "CSV in Documents / GTA San Andreas User Files / SAP"),regular,muted);
        return;
    }
    if (hit(18,132,220,174))
    {
        const auto* tip=tr("FPS игры. Генерация кадров недоступна, пока сцена и интерфейс выводятся вместе.",
                           "Game FPS. Frame generation is unavailable while the scene and UI share the same output.");
        d->AddText(regular,regular->FontSize,pt(22,444),fg,tip,nullptr,648*s);
        return;
    }
    if (hovered==Assets && chainReady)
    {
        text(22,456,tr("RpGeometryLock: предыдущий обработчик сохранён.",
                       "RpGeometryLock: the previous handler remains in the call chain."),regular,mint);
        return;
    }
    if (hovered==Early && Get(Early)==External)
    {
        sprintf_s(str,tr("Код изменён по адресу 0x%08X. Вызовы игры сохранены.",
                         "Code changed at 0x%08X. Native callbacks stay active."),earlyChanged.load());
        text(22,456,str,regular,amber);
        return;
    }
    if (hovered==Packets && meshReuse.load(std::memory_order_relaxed))
    {
        text(22,456,tr("Кэш геометрии: повторное использование подтверждено.",
                       "Geometry cache: decoded mesh reuse confirmed."),regular,mint);
        return;
    }
    if (hovered>=Alpha && hovered<=Early && Get(Packets)==Disabled)
    {
        text(22,456,tr("Эксперимент D3D9: [World] PacketRenderer=1. Нужен перезапуск.",
                       "D3D9 experiment: set [World] PacketRenderer=1 and restart."),regular,muted);
        return;
    }
    if (hovered!=Count || hit(18,318,220,113))
    {
        const auto* tip=hovered!=Count?tips[hovered]:tr("Подтверждено: выполнение отмечено хотя бы один раз за сеанс.","Used means the optimization ran at least once this session.");
        d->AddText(regular,regular->FontSize,pt(22,width(tip,regular)>648?444.f:456.f),fg,tip,nullptr,648*s);
        return;
    }
    if(page==3 && (matrixReady || bonesReady))
    {
        const auto label = [&](bool installed, bool used) {
            return stateLabels[used ? Used : installed ? Installed : Missing];
        };
        sprintf_s(str,tr("Матрицы: %s    Кости: %s","Matrices: %s    Bones: %s"),
                  label(matrixReady,matrixUsed.load()),label(bonesReady,bonesUsed.load()));
        text(22,456,str,regular,fg);
        return;
    }
    if(saveFailed) text(22,456,tr("Язык выбран только для сеанса","Language changed for this session only"),regular,amber);
    else if(!active) text(22,456,tr("SAP выключен. Статусы показаны за сеанс.","SAP off. Status covers this session."),regular,amber);
    else if(page==0 && !std::strcmp(world,"verified_commands"))
    {
        if (region) sprintf_s(str,tr("Проверка команд D3D9  /  RW 0x%06X","D3D9 verification  /  RW 0x%06X"),region);
        else sprintf_s(str,tr("Проверка команд D3D9","D3D9 verification"));
        text(22,456,str,regular,amber);
    }
    else if(page==0 && !std::strcmp(world,"asset_hooks"))
    {
        if(region) sprintf_s(str,tr("Проверка ресурсов (0x%06X)","Resource check (0x%06X)"),region);
        else sprintf_s(str,tr("Без ресурсов мира пакеты недоступны","Missing world resources for packets"));
        text(22,456,str,regular,amber);
    }
    else if(page==0 && region)
    {
        sprintf_s(str,tr("Проверка рендера: 0x%06X","Render check 0x%06X"),region);
        text(22,456,str,regular,amber);
    }
    else text(22,456,tr("Наведите курсор на строку для пояснения","Hover over a row for details"),regular,muted);
#ifdef SAP_PROFILE
    if (hit(455,443,219,47) && filename[0])
    {
        box(14,445,677,485,card,6);
        text(22,456,filename,regular,fg);
        return;
    }
    const int status=logging.load();
    right(668,456,status<0?tr("Ошибка CSV","CSV error"):status==2?"CSV / %TEMP%":
          rec?tr("Запись на паузе","Recording paused"):status==1?tr("CSV сохранён","CSV saved"):
          tr("Запись выкл.","Recording off"),status<0?amber:muted);
#endif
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
ULONGLONG start{};
unsigned frames{};
}

void PollInput() noexcept
{
    SyncCursor();
    if (!performance::InForeground())
    {
        start = frames = head = points = 0;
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
    const auto now = testClock;
#else
    const auto now = GetTickCount64();
#endif
    if (!start) start = now;
    else if (++frames && now - start >= 125)
    {
        fps = 1000.f * frames / static_cast<float>(now - start);
#ifdef SAP_MENU_TEST
        testRate = fps;
#endif
        graph[head] = fps;
        head = (head + 1) % 64;
        points = std::min(points + 1, 64u);
        frames = 0;
        start = now;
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
