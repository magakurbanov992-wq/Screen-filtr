// arc_cheat.cpp — C++17, Win x64, MSVC
// Arc Raiders: radar + 3D positional beep

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <TlHelp32.h>
#include <mmsystem.h>
#include <vector>
#include <cmath>
#include <cstdio>
#include <cstdint>

#pragma comment(lib, "winmm.lib")

// ================= OFFSETS =================
static const uintptr_t OFF_GWORLD         = 0x7E9A5C0;
static const uintptr_t OFF_PERSISTLEVEL   = 0x38;
static const uintptr_t OFF_LEVEL_ACTORS   = 0xA0;
static const uintptr_t OFF_LEVEL_COUNT    = 0xA8;
static const uintptr_t OFF_ACTOR_ROOT     = 0x130;
static const uintptr_t OFF_COMP_LOC       = 0x128;
static const uintptr_t OFF_ACTOR_PSTATE   = 0x2A8;
static const uintptr_t OFF_GI_LOCALPLAYER = 0x38;
static const uintptr_t OFF_LP_CONTROLLER  = 0x30;
static const uintptr_t OFF_PC_CAMERA      = 0x2C0;
static const uintptr_t OFF_CAM_LOC        = 0x1A0;
static const uintptr_t OFF_CAM_ROT        = 0x1AC;
static const uintptr_t OFF_CAM_FOV        = 0x1B8;
static const uintptr_t OFF_GI_PTR         = 0x1A0;

// ================= TYPES =================
struct FVector { float X, Y, Z; };
struct FRotator { float Pitch, Yaw, Roll; };

// ================= GLOBALS =================
static HANDLE      g_proc   = nullptr;
static uintptr_t   g_base   = 0;
static uintptr_t   g_gworld = 0;
static HWND        g_wnd    = nullptr;
static HDC         g_memDC  = nullptr;
static HBITMAP     g_bmp    = nullptr;
static uint32_t*   g_pix    = nullptr;
static int         g_W = 1920, g_H = 1080;
static FVector     g_camLoc{};
static FRotator    g_camRot{};
static float       g_camFov = 90.f;

static const float SOUND_RANGE = 40.f;
static const DWORD SOUND_COOLDOWN = 220;
static DWORD g_lastBeep = 0;

// ================= RPM =================
template<typename T> static T Read(uintptr_t a){ T v{}; ReadProcessMemory(g_proc,(LPCVOID)a,&v,sizeof(T),nullptr); return v; }
static uintptr_t ReadPtr(uintptr_t a){ return Read<uintptr_t>(a); }

// ================= PROCESS =================
static uintptr_t GetModuleBase(const wchar_t* name, DWORD pid){
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE|TH32CS_SNAPMODULE32, pid);
    if (snap==INVALID_HANDLE_VALUE) return 0;
    MODULEENTRY32W me{}; me.dwSize=sizeof(me);
    uintptr_t base=0;
    if (Module32FirstW(snap,&me)) do {
        if (_wcsicmp(me.szModule,name)==0){ base=(uintptr_t)me.modBaseAddr; break; }
    } while (Module32NextW(snap,&me));
    CloseHandle(snap);
    return base;
}
static bool Attach(){
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if (snap==INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{}; pe.dwSize=sizeof(pe);
    DWORD pid=0;
    if (Process32FirstW(snap,&pe)) do {
        if (_wcsicmp(pe.szExeFile,L"PioneerGame.exe")==0){ pid=pe.th32ProcessID; break; }
    } while (Process32NextW(snap,&pe));
    CloseHandle(snap);
    if (!pid) return false;
    g_proc = OpenProcess(PROCESS_VM_READ|PROCESS_QUERY_INFORMATION, FALSE, pid);
    if (!g_proc) return false;
    g_base = GetModuleBase(L"PioneerGame.exe", pid);
    return g_base != 0;
}

// ================= CAMERA =================
static void UpdateCamera(){
    uintptr_t gi = ReadPtr(g_gworld + OFF_GI_PTR);
    if (!gi) return;
    uintptr_t lpArr = ReadPtr(gi + OFF_GI_LOCALPLAYER);
    if (!lpArr) return;
    uintptr_t lp = ReadPtr(lpArr);
    if (!lp) return;
    uintptr_t pc = ReadPtr(lp + OFF_LP_CONTROLLER);
    if (!pc) return;
    uintptr_t cam = ReadPtr(pc + OFF_PC_CAMERA);
    if (!cam) return;
    g_camLoc = Read<FVector>(cam + OFF_CAM_LOC);
    g_camRot = Read<FRotator>(cam + OFF_CAM_ROT);
    g_camFov = Read<float>(cam + OFF_CAM_FOV);
}

// ================= ACTORS =================
struct Actor { uintptr_t addr; FVector loc; float dist; };
static std::vector<Actor> g_actors;

static void UpdateActors(){
    g_actors.clear();
    uintptr_t level = ReadPtr(g_gworld + OFF_PERSISTLEVEL);
    if (!level) return;
    uintptr_t arr = ReadPtr(level + OFF_LEVEL_ACTORS);
    uint32_t  cnt = Read<uint32_t>(level + OFF_LEVEL_COUNT);
    if (!arr || cnt==0 || cnt>20000) return;

    for (uint32_t i=0;i<cnt;i++){
        uintptr_t a = ReadPtr(arr + i*8);
        if (!a) continue;
        uintptr_t rc = ReadPtr(a + OFF_ACTOR_ROOT);
        if (!rc) continue;
        FVector loc = Read<FVector>(rc + OFF_COMP_LOC);
        if (loc.X==0 && loc.Y==0 && loc.Z==0) continue;

        uintptr_t ps = ReadPtr(a + OFF_ACTOR_PSTATE);
        if (!ps) continue;

        Actor ac{};
        ac.addr = a;
        ac.loc  = loc;
        ac.dist = sqrtf(
            (loc.X-g_camLoc.X)*(loc.X-g_camLoc.X)+
            (loc.Y-g_camLoc.Y)*(loc.Y-g_camLoc.Y)+
            (loc.Z-g_camLoc.Z)*(loc.Z-g_camLoc.Z));
        g_actors.push_back(ac);
    }
}

// ================= DRAW =================
static inline void Put(int x,int y,uint32_t c){
    if ((unsigned)x<(unsigned)g_W && (unsigned)y<(unsigned)g_H)
        g_pix[y*g_W+x]=c;
}
static void Line(int x1,int y1,int x2,int y2,uint32_t c){
    int dx=abs(x2-x1),dy=abs(y2-y1);
    int sx=x1<x2?1:-1, sy=y1<y2?1:-1, err=dx-dy;
    for(;;){
        Put(x1,y1,c);
        if(x1==x2&&y1==y2) break;
        int e2=err*2;
        if(e2>-dy){err-=dy;x1+=sx;}
        if(e2< dx){err+=dx;y1+=sy;}
    }
}
static void Circle(int cx,int cy,int r,uint32_t c){
    for(int a=0;a<360;a++){
        float rad=a*3.14159265f/180.f;
        Put(cx+(int)(cosf(rad)*r), cy+(int)(sinf(rad)*r), c);
    }
}
static void FillCircle(int cx,int cy,int r,uint32_t c){
    for(int y=-r;y<=r;y++)
        for(int x=-r;x<=r;x++)
            if(x*x+y*y<=r*r) Put(cx+x,cy+y,c);
}

// ================= RADAR =================
static void DrawRadar(){
    const int cx = 160, cy = 160, R = 120;
    const float range = 300.f;

    FillCircle(cx, cy, R, 0xFF101010);
    Circle(cx, cy, R, 0xFF00FF00);
    Circle(cx, cy, R/2, 0xFF004400);
    Line(cx-R, cy, cx+R, cy, 0xFF004400);
    Line(cx, cy-R, cx, cy+R, 0xFF004400);

    float yaw = g_camRot.Yaw * 3.14159265f/180.f;
    float halfFov = g_camFov * 0.5f * 3.14159265f/180.f;
    for (float a = -halfFov; a <= halfFov; a += 0.02f){
        float ang = -yaw + a - 3.14159265f/2.f;
        int px = cx + (int)(cosf(ang)*R);
        int py = cy + (int)(sinf(ang)*R);
        Line(cx, cy, px, py, 0xFF00AA00);
    }

    for (const auto& a : g_actors){
        if (a.dist > range) continue;
        float dx = a.loc.X - g_camLoc.X;
        float dy = a.loc.Y - g_camLoc.Y;
        float dz = a.loc.Z - g_camLoc.Z;

        float rx = dx*cosf(-yaw) - dy*sinf(-yaw);
        float ry = dx*sinf(-yaw) + dy*cosf(-yaw);
        int px = cx + (int)(rx / range * R);
        int py = cy + (int)(ry / range * R);

        uint32_t col;
        if (a.dist < 100.f)      col = 0xFF00FF00;
        else if (a.dist < 200.f) col = 0xFFFFFF00;
        else if (a.dist < 300.f) col = 0xFFFF8000;
        else                     col = 0xFFFF0000;

        if (a.dist < 30.f && (GetTickCount()/200)%2==0) col = 0xFFFFFFFF;

        Put(px, py, col); Put(px+1, py, col);
        Put(px, py+1, col); Put(px+1, py+1, col);

        if (dz > 15.f) { Put(px, py-2, col); Put(px-1, py-1, col); Put(px+1, py-1, col); }
        else if (dz < -15.f) { Put(px, py+2, col); Put(px-1, py+1, col); Put(px+1, py+1, col); }
    }
    FillCircle(cx, cy, 2, 0xFFFFFFFF);
}

// ================= 3D SOUND =================
static void UpdateSound(){
    if (GetTickCount() - g_lastBeep < SOUND_COOLDOWN) return;

    const Actor* nearest = nullptr;
    float best = SOUND_RANGE + 1.f;
    for (const auto& a : g_actors){
        if (a.dist < best){ best = a.dist; nearest = &a; }
    }
    if (!nearest) return;

    float yaw = g_camRot.Yaw * 3.14159265f/180.f;
    float dx = nearest->loc.X - g_camLoc.X;
    float dy = nearest->loc.Y - g_camLoc.Y;
    float dz = nearest->loc.Z - g_camLoc.Z;

    float rx = dx*cosf(-yaw) - dy*sinf(-yaw);
    float ry = dx*sinf(-yaw) + dy*cosf(-yaw);

    float pan = rx / SOUND_RANGE;
    if (pan < -1.f) pan = -1.f;
    if (pan >  1.f) pan =  1.f;

    float t = 1.f - (nearest->dist / SOUND_RANGE);
    if (t < 0.f) t = 0.f;
    if (t > 1.f) t = 1.f;
    DWORD freq = (DWORD)(500 + t * 700);

    if (dz > 15.f)  freq += 150;
    if (dz < -15.f) freq -= 100;

    if (pan < -0.3f){
        Beep(freq, 25); Sleep(10); Beep(freq, 25);
    } else if (pan > 0.3f){
        Beep(freq + 200, 25); Sleep(10); Beep(freq + 200, 25);
    } else {
        Beep(freq, 40);
    }

    g_lastBeep = GetTickCount();
}

// ================= RENDER =================
static void Render(){
    memset(g_pix,0,(size_t)g_W*g_H*4);
    DrawRadar();
}

// ================= OVERLAY =================
static LRESULT CALLBACK WndProc(HWND h,UINT m,WPARAM w,LPARAM l){
    if(m==WM_DESTROY){PostQuitMessage(0);return 0;}
    return DefWindowProcW(h,m,w,l);
}
static bool InitOverlay(){
    WNDCLASSEXW wc{}; wc.cbSize=sizeof(wc);
    wc.lpfnWndProc=WndProc;
    wc.hInstance=GetModuleHandleW(nullptr);
    wc.lpszClassName=L"ARFoxOverlay";
    RegisterClassExW(&wc);
    g_wnd = CreateWindowExW(
        WS_EX_TOPMOST|WS_EX_TRANSPARENT|WS_EX_LAYERED,
        L"ARFoxOverlay", L"", WS_POPUP,
        0,0,g_W,g_H, nullptr,nullptr,wc.hInstance,nullptr);
    if(!g_wnd) return false;
    SetLayeredWindowAttributes(g_wnd,0,255,LWA_ALPHA);
    ShowWindow(g_wnd,SW_SHOW);

    HDC scr = GetDC(g_wnd);
    g_memDC = CreateCompatibleDC(scr);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth=g_W;
    bmi.bmiHeader.biHeight=-g_H;
    bmi.bmiHeader.biPlanes=1;
    bmi.bmiHeader.biBitCount=32;
    bmi.bmiHeader.biCompression=BI_RGB;
    g_bmp = CreateDIBSection(g_memDC,&bmi,DIB_RGB_COLORS,(void**)&g_pix,nullptr,0);
    SelectObject(g_memDC,g_bmp);
    ReleaseDC(g_wnd,scr);
    return g_pix != nullptr;
}
static void Present(){
    HDC hdc = GetDC(g_wnd);
    BitBlt(hdc,0,0,g_W,g_H,g_memDC,0,0,SRCCOPY);
    ReleaseDC(g_wnd,hdc);
}

// ================= MAIN =================
int main(){
    printf("[Fox] Arc Raiders: radar + 3D beep\n");
    if(!Attach()){ printf("[!] PioneerGame.exe не найден.\n"); system("pause"); return 1; }
    printf("[+] attached, base=0x%llX\n", (unsigned long long)g_base);
    g_W = GetSystemMetrics(SM_CXSCREEN);
    g_H = GetSystemMetrics(SM_CYSCREEN);
    if(!InitOverlay()){ printf("[!] overlay fail\n"); system("pause"); return 1; }
    printf("[+] overlay ready %dx%d\n", g_W, g_H);
    printf("[*] END = exit\n");

    while(true){
        g_gworld = ReadPtr(g_base + OFF_GWORLD);
        if(g_gworld){
            UpdateCamera();
            UpdateActors();
            Render();
            Present();
            UpdateSound();
        }
        if(GetAsyncKeyState(VK_END)&0x8000) break;
        Sleep(16);
    }
    if(g_proc) CloseHandle(g_proc);
    return 0;
}
