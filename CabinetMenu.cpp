// Stand-in for the cabinet's plug-ins (I/O board, coin door, card reader, database, linking).
// Loaded by AMPlayer.exe as version.dll. It also keeps the player away from the PC:
// registry access goes to memory, and only the game set in CabinetMenu.ini can be started.
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <shellapi.h>
#include <mmsystem.h>
#include <xinput.h>
#include <cstdio>
#include <cstdarg>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#define FWD(n) __pragma(comment(linker, "/export:" #n "=C:\\Windows\\System32\\version." #n))
FWD(GetFileVersionInfoA) FWD(GetFileVersionInfoByHandle) FWD(GetFileVersionInfoExA) FWD(GetFileVersionInfoExW)
FWD(GetFileVersionInfoSizeA) FWD(GetFileVersionInfoSizeExA) FWD(GetFileVersionInfoSizeExW) FWD(GetFileVersionInfoSizeW)
FWD(GetFileVersionInfoW) FWD(VerFindFileA) FWD(VerFindFileW) FWD(VerInstallFileA) FWD(VerInstallFileW)
FWD(VerLanguageNameA) FWD(VerLanguageNameW) FWD(VerQueryValueA) FWD(VerQueryValueW)

// ---- Zeus plug-in API (from ZeusPlugIn.h) ----
enum { ZEUSGVR_REGISTER_EVENT = 1, ZEUSGVR_REGISTER_PROPERTY = 3, ZEUSGVR_REGISTER_METHOD = 4, ZEUSGVR_EVENT = 5 };
enum { T_VOID, T_STRING, T_LONG, T_FLOAT, T_BOOL };
struct sZeusMessage { unsigned msg; const char* name; unsigned param1; void* param2; void** param3; void* result; bool handled; };
struct sGvrPropertyEntry { const char* propname; long proptype; long propflags; int id; void* getcallback; void* setcallback; };
struct sGvrMethodEntry { const char* name; int id; int argcount; void* callback; int* argtypes; int rettype; void* argv; };
typedef void* (*ZeusMessageSendFN)(sZeusMessage*);

static HMODULE Self;
static std::string BinDir, RootDir, IniPath, GameExe, GameDir;
static HWND Window;
static ZeusMessageSendFN Send;
static std::recursive_mutex Lock;

static void Log(const char* f, ...)
{
	static FILE* file = nullptr;
	std::lock_guard<std::recursive_mutex> l(Lock);
	if (!file) file = _fsopen((RootDir + "\\CabinetMenu.log").c_str(), "w", _SH_DENYWR);
	if (!file) return;
	SYSTEMTIME t; GetLocalTime(&t);
	fprintf(file, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
	va_list a; va_start(a, f); vfprintf(file, f, a); va_end(a);
	fputc('\n', file); fflush(file);
}

static std::string Ini(const char* s, const char* k, const char* d)
{
	char b[1024]; GetPrivateProfileStringA(s, k, d, b, sizeof b, IniPath.c_str()); return b;
}
static int IniInt(const char* s, const char* k, int d) { return GetPrivateProfileIntA(s, k, d, IniPath.c_str()); }

static std::string Lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }

// ---- Registry: the player's own keys live in memory, everything else is read-only ----
struct Value { DWORD type; std::string data; };
static std::map<std::string, std::map<std::string, Value>> Reg;
static std::vector<std::string> RegHandles;
static const UINT_PTR HANDLE_BASE = 0x5A000000;
static const char* CARBON_KEY = "software\\globalvr\\carbon";

static bool IsVirtual(HKEY h, std::string* path)
{
	UINT_PTR i = (UINT_PTR)h - HANDLE_BASE;
	if (i >= RegHandles.size()) return false;
	*path = RegHandles[i]; return true;
}
static bool WantVirtual(const std::string& p)
{
	return p.find("globalvr") != p.npos || p.find("software\\gvr") == 0 || p.find("anark") != p.npos;
}
static HKEY MakeHandle(const std::string& p)
{
	for (size_t i = 0; i < RegHandles.size(); i++) if (RegHandles[i] == p) return (HKEY)(HANDLE_BASE + i);
	RegHandles.push_back(p); return (HKEY)(HANDLE_BASE + RegHandles.size() - 1);
}
static void SetStr(const char* name, const std::string& v)
{
	std::lock_guard<std::recursive_mutex> l(Lock);
	Reg[CARBON_KEY][Lower(name)] = { REG_SZ, std::string(v.c_str(), v.size() + 1) };
}
static LONG OpenKey(HKEY root, LPCSTR sub, HKEY* out)
{
	std::lock_guard<std::recursive_mutex> l(Lock);
	std::string s = Lower(sub ? sub : ""), base;
	if (IsVirtual(root, &base)) s = s.empty() ? base : base + "\\" + s;
	else if (!WantVirtual(s)) return RegOpenKeyExA(root, sub, 0, KEY_READ, out);
	while (!s.empty() && s.back() == '\\') s.pop_back();
	*out = MakeHandle(s);
	return ERROR_SUCCESS;
}
static LONG WINAPI hRegOpenKeyExA(HKEY k, LPCSTR s, DWORD, REGSAM, PHKEY o) { return OpenKey(k, s, o); }
static LONG WINAPI hRegOpenKeyA(HKEY k, LPCSTR s, PHKEY o) { return OpenKey(k, s, o); }
static LONG WINAPI hRegCreateKeyExA(HKEY k, LPCSTR s, DWORD, LPSTR, DWORD, REGSAM, LPSECURITY_ATTRIBUTES, PHKEY o, LPDWORD d)
{
	if (d) *d = REG_OPENED_EXISTING_KEY;
	return OpenKey(k, s, o);
}
static LONG WINAPI hRegCloseKey(HKEY k) { std::string p; return IsVirtual(k, &p) ? ERROR_SUCCESS : RegCloseKey(k); }
static LONG WINAPI hRegQueryValueExA(HKEY k, LPCSTR n, LPDWORD r, LPDWORD t, LPBYTE d, LPDWORD c)
{
	std::lock_guard<std::recursive_mutex> l(Lock);
	std::string p;
	if (!IsVirtual(k, &p)) return RegQueryValueExA(k, n, r, t, d, c);
	auto& key = Reg[p];
	auto it = key.find(Lower(n ? n : ""));
	if (it == key.end()) { Log("reg: no value %s\\%s", p.c_str(), n ? n : ""); return ERROR_FILE_NOT_FOUND; }
	if (t) *t = it->second.type;
	DWORD have = c ? *c : 0, need = (DWORD)it->second.data.size();
	if (c) *c = need;
	if (!d) return ERROR_SUCCESS;
	if (have < need) return ERROR_MORE_DATA;
	memcpy(d, it->second.data.data(), need);
	return ERROR_SUCCESS;
}
static LONG WINAPI hRegSetValueExA(HKEY k, LPCSTR n, DWORD, DWORD t, const BYTE* d, DWORD c)
{
	std::lock_guard<std::recursive_mutex> l(Lock);
	std::string p;
	if (!IsVirtual(k, &p)) { Log("reg: refused write of %s", n ? n : ""); return ERROR_ACCESS_DENIED; }
	std::string v((const char*)d, c);
	if (t == REG_SZ && (v.empty() || v.back())) v.push_back('\0');
	std::string low = Lower(n ? n : "");
	if (low != "uptimeend" && low.find("fontinfo") == low.npos) Log("reg: %s = %s", n ? n : "", t == REG_DWORD && c == 4 ? std::to_string(*(DWORD*)d).c_str() : v.c_str());
	Reg[p][low] = { t, v };
	return ERROR_SUCCESS;
}
static LONG WINAPI hRegDeleteValueA(HKEY k, LPCSTR n)
{
	std::lock_guard<std::recursive_mutex> l(Lock);
	std::string p;
	if (!IsVirtual(k, &p)) return ERROR_ACCESS_DENIED;
	return Reg[p].erase(Lower(n ? n : "")) ? ERROR_SUCCESS : ERROR_FILE_NOT_FOUND;
}
static LONG WINAPI hRegDeleteKeyA(HKEY, LPCSTR) { return ERROR_ACCESS_DENIED; }
static LONG WINAPI hRegQueryInfoKeyA(HKEY k, LPSTR a, LPDWORD b, LPDWORD c, LPDWORD d, LPDWORD e, LPDWORD f, LPDWORD g, LPDWORD h, LPDWORD i, LPDWORD j, PFILETIME m)
{
	std::string p;
	if (!IsVirtual(k, &p)) return RegQueryInfoKeyA(k, a, b, c, d, e, f, g, h, i, j, m);
	for (LPDWORD x : { d, e, f, g, h, i, j }) if (x) *x = 0;
	return ERROR_SUCCESS;
}
static LONG WINAPI hRegEnumKeyExA(HKEY k, DWORD i, LPSTR n, LPDWORD c, LPDWORD r, LPSTR s, LPDWORD t, PFILETIME f)
{
	std::string p; return IsVirtual(k, &p) ? ERROR_NO_MORE_ITEMS : RegEnumKeyExA(k, i, n, c, r, s, t, f);
}
static LONG WINAPI hRegEnumKeyA(HKEY k, DWORD i, LPSTR n, DWORD c) { std::string p; return IsVirtual(k, &p) ? ERROR_NO_MORE_ITEMS : RegEnumKeyA(k, i, n, c); }
static LONG WINAPI hRegEnumValueA(HKEY k, DWORD i, LPSTR n, LPDWORD c, LPDWORD r, LPDWORD t, LPBYTE d, LPDWORD e)
{
	std::string p; return IsVirtual(k, &p) ? ERROR_NO_MORE_ITEMS : RegEnumValueA(k, i, n, c, r, t, d, e);
}

// ---- Starting the game ----
static HANDLE GameProcess;

// The game writes its results to the real registry. Without admin rights Windows moves them to the user's VirtualStore,
// so take the copy that was changed last, and only if that was after the game started.
static FILETIME GameStart;
static HKEY OpenResults()
{
	HKEY best = nullptr; FILETIME newest = GameStart;
	struct { HKEY root; const char* path; } places[] = {
		{ HKEY_LOCAL_MACHINE, "SOFTWARE\\WOW6432Node\\GlobalVR\\CARBON" },
		{ HKEY_CURRENT_USER, "Software\\Classes\\VirtualStore\\MACHINE\\SOFTWARE\\WOW6432Node\\GlobalVR\\CARBON" },
	};
	for (auto& p : places)
	{
		HKEY k; FILETIME t = {};
		if (RegOpenKeyExA(p.root, p.path, 0, KEY_READ | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) continue;
		RegQueryInfoKeyA(k, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &t);
		if (CompareFileTime(&t, &newest) < 0) { RegCloseKey(k); continue; }
		if (best) RegCloseKey(best);
		best = k; newest = t;
	}
	return best;
}
static void CollectResults()
{
	if (!GameProcess || WaitForSingleObject(GameProcess, 0) != WAIT_OBJECT_0) return;
	CloseHandle(GameProcess); GameProcess = nullptr;
	if (HKEY k = OpenResults())
	{
		for (const char* n : { "Result_Status", "Result_Place", "Result_FinishTime", "Result_MilesDriven", "Result_DriftPoints", "Result_CareerWon" })
		{
			char b[256] = {}; DWORD t = 0, c = sizeof b - 1;
			if (RegQueryValueExA(k, n, nullptr, &t, (BYTE*)b, &c) != ERROR_SUCCESS) continue;
			SetStr(n, t == REG_DWORD ? std::to_string(*(DWORD*)b) : std::string(b));
			Log("result: %s = %s", n, Reg[CARBON_KEY][Lower(n)].data.c_str());
		}
		RegCloseKey(k);
	}
	else Log("result: none written");
	// 0 is "crashed", which leads to a dongle check screen. Leaving a race early looks the same, so use "did not finish"
	auto& s = Reg[CARBON_KEY]["result_status"];
	if (s.data.c_str() != std::string("1")) SetStr("Result_Status", "2");
}

static BOOL WINAPI hCreateProcessA(LPCSTR app, LPSTR cmd, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES, BOOL, DWORD, LPVOID, LPCSTR dir, LPSTARTUPINFOA, LPPROCESS_INFORMATION pi)
{
	Log("launch request: app=%s cmd=%s dir=%s", app ? app : "", cmd ? cmd : "", dir ? dir : "");
	std::string c = cmd ? cmd : "", prefix = "GAME\\GAME";
	size_t at = c.find(prefix);
	// The player ignores failures and waits on the process handle, so give it one that is already done
	auto skip = [pi](const char* why) { Log("%s", why); *pi = {}; pi->hProcess = CreateEventA(nullptr, TRUE, TRUE, nullptr); return TRUE; };
	if (at == c.npos) return skip("refused");
	std::string line = "\"" + GameExe + "\"" + c.substr(at + prefix.size());
	// Without a size in the ini, leave the resolution to the game's (or NFSCaJailbreak's) own settings
	if (!IniInt("Game", "Width", 0))
		for (const char* o : { " -width ", " -height " })
			if (size_t s = line.find(o); s != line.npos) line.erase(s, line.find(' ', s + strlen(o)) - s);
	std::vector<char> buf(line.begin(), line.end()); buf.push_back(0);
	Log("starting: %s", line.c_str());
	if (IniInt("Main", "TestLaunch", 0)) {
		SetStr("Result_Status", "1"); SetStr("Result_Place", "1"); SetStr("Result_FinishTime", "123.456"); SetStr("Result_MilesDriven", "2.50"); SetStr("Result_DriftPoints", "0");
		return skip("TestLaunch is on, not started. Using a made-up win");
	}
	GetSystemTimeAsFileTime(&GameStart);
	STARTUPINFOA si = { sizeof si };
	if (!CreateProcessA(GameExe.c_str(), buf.data(), nullptr, nullptr, FALSE, 0, nullptr, GameDir.c_str(), &si, pi)) { Log("error %lu", GetLastError()); return skip("could not start the game"); }
	AllowSetForegroundWindow(pi->dwProcessId);
	DuplicateHandle(GetCurrentProcess(), pi->hProcess, GetCurrentProcess(), &GameProcess, 0, FALSE, DUPLICATE_SAME_ACCESS);
	return TRUE;
}
static BOOL WINAPI hShellExecuteExA(LPSHELLEXECUTEINFOA e) { Log("refused ShellExecute: %s", e->lpFile ? e->lpFile : ""); SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
static HINSTANCE WINAPI hShellExecuteW(HWND, LPCWSTR, LPCWSTR f, LPCWSTR, LPCWSTR, INT) { Log("refused ShellExecute: %ls", f ? f : L""); return (HINSTANCE)5; }
static BOOL WINAPI hDeleteFileA(LPCSTR f) { Log("refused DeleteFile: %s", f ? f : ""); SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
static void* WINAPI hInternetConnectA(void*, LPCSTR h, WORD, LPCSTR, LPCSTR, DWORD, DWORD, DWORD_PTR) { Log("refused connection: %s", h ? h : ""); SetLastError(12029); return nullptr; }
static HHOOK WINAPI hSetWindowsHookExA(int id, HOOKPROC p, HINSTANCE m, DWORD t)
{
	if (!t) { Log("refused global hook %d", id); SetLastError(ERROR_ACCESS_DENIED); return nullptr; }
	return SetWindowsHookExA(id, p, m, t);
}
static void WINAPI hOutputDebugStringA(LPCSTR s)
{
	std::string t = s ? s : ""; while (!t.empty() && (t.back() == '\n' || t.back() == '\r')) t.pop_back();
	if (!t.empty()) Log("| %s", t.c_str());
}
static HMODULE LoadLib(LPCSTR n, DWORD flags, bool ex)
{
	std::string l = Lower(n ? n : "");
	if (l.find("gvrparsexml") != l.npos || l.find("cabinetmenu") != l.npos) return Self;
	HMODULE m = ex ? LoadLibraryExA(n, nullptr, flags) : LoadLibraryA(n);
	Log("load %s -> %p", n ? n : "", m);
	return m;
}
static HMODULE WINAPI hLoadLibraryA(LPCSTR n) { return LoadLib(n, 0, false); }
static HMODULE WINAPI hLoadLibraryExA(LPCSTR n, HANDLE, DWORD f) { return LoadLib(n, f, true); }

static const struct { const char* name; void* fn; } Hooks[] = {
#define H(n) { #n, (void*)h##n }
	H(RegOpenKeyExA), H(RegOpenKeyA), H(RegCreateKeyExA), H(RegCloseKey), H(RegQueryValueExA), H(RegSetValueExA), H(RegDeleteValueA), H(RegDeleteKeyA),
	H(RegQueryInfoKeyA), H(RegEnumKeyExA), H(RegEnumKeyA), H(RegEnumValueA), H(CreateProcessA), H(ShellExecuteExA), H(ShellExecuteW), H(DeleteFileA),
	H(InternetConnectA), H(SetWindowsHookExA), H(OutputDebugStringA), H(LoadLibraryA), H(LoadLibraryExA),
};
static void InstallHooks()
{
	auto* base = (BYTE*)GetModuleHandleA(nullptr);
	auto* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
	auto* d = (IMAGE_IMPORT_DESCRIPTOR*)(base + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
	int done = 0;
	for (; d->Name; d++)
	{
		auto* names = (IMAGE_THUNK_DATA*)(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
		auto* iat = (IMAGE_THUNK_DATA*)(base + d->FirstThunk);
		for (; names->u1.AddressOfData; names++, iat++)
		{
			if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
			auto* n = (const char*)((IMAGE_IMPORT_BY_NAME*)(base + names->u1.AddressOfData))->Name;
			for (auto& h : Hooks) if (!strcmp(h.name, n))
			{
				DWORD o; VirtualProtect(&iat->u1.Function, 4, PAGE_READWRITE, &o);
				iat->u1.Function = (DWORD_PTR)h.fn; done++;
				VirtualProtect(&iat->u1.Function, 4, o, &o);
			}
		}
	}
	Log("hooks: %d of %d", done, (int)std::size(Hooks));
}

// ---- Input ----
static struct { int x, gas, brake; bool btn[16]; } In;
enum { B_START, B_VIEW, B_LOOKBACK, B_MUSIC, B_NOS, B_EBRAKE, B_COUNT };
static const char* ButtonNames[B_COUNT] = { "Start", "View", "LookBack", "Music", "Nos", "Ebrake" };
static const int Keys[B_COUNT][2] = { { VK_RETURN, 'S' }, { 'V', 0 }, { 'L', VK_BACK }, { 'M', 0 }, { 'N', 0 }, { 'E', VK_SPACE } };
static const WORD PadKeys[B_COUNT] = { XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_START, XINPUT_GAMEPAD_Y, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_RIGHT_SHOULDER, XINPUT_GAMEPAD_LEFT_SHOULDER };
static long SelRange = 0, Sel = 0;

static std::string Events[B_COUNT][3];

static void FireEvent(const char* n)
{
	sZeusMessage m = {}; m.msg = ZEUSGVR_EVENT; m.name = "CabinetMenu"; m.param2 = (void*)n; Send(&m);
}
static void PollInput()
{
	DWORD pid = 0; GetWindowThreadProcessId(GetForegroundWindow(), &pid);
	bool focus = pid == GetCurrentProcessId() && !GameProcess;
	auto key = [&](int v) { return focus && v && (GetAsyncKeyState(v) & 0x8000); };
	static auto GetState = (DWORD(WINAPI*)(DWORD, XINPUT_STATE*))GetProcAddress(LoadLibraryA("xinput1_4.dll"), "XInputGetState");
	static DWORD nextPad = 0;
	XINPUT_STATE pad = {};
	if (focus && GetState && GetTickCount() >= nextPad && GetState(0, &pad) != ERROR_SUCCESS) { pad = {}; nextPad = GetTickCount() + 2000; }
	auto& g = pad.Gamepad;

	int x = (key(VK_RIGHT) ? 100 : 0) - (key(VK_LEFT) ? 100 : 0);
	if (g.wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) x = 100;
	if (g.wButtons & XINPUT_GAMEPAD_DPAD_LEFT) x = -100;
	if (!x && abs(g.sThumbLX) > 8000) x = g.sThumbLX * 100 / 32768;
	In.x = x;
	In.gas = key(VK_UP) ? 100 : g.bRightTrigger * 100 / 255;
	In.brake = key(VK_DOWN) ? 100 : g.bLeftTrigger * 100 / 255;

	// Lists with a fixed number of entries read a position instead of the wheel
	static int lastDir = 0; static DWORD repeat = 0;
	int dir = x > 30 ? 1 : x < -30 ? -1 : 0; DWORD now = GetTickCount();
	if (dir && (dir != lastDir || now >= repeat)) { Sel += dir; repeat = now + (dir != lastDir ? 400 : 150); }
	lastDir = dir;
	if (Sel >= SelRange) Sel = SelRange - 1;
	if (Sel < 0) Sel = 0;

	for (int i = 0; i < B_COUNT; i++)
	{
		bool down = key(Keys[i][0]) || key(Keys[i][1]) || (g.wButtons & PadKeys[i]);
		if (down == In.btn[i]) continue;
		In.btn[i] = down;
		if (down) { Log("button %s", ButtonNames[i]); FireEvent(Events[i][0].c_str()); FireEvent(Events[i][1].c_str()); }
		else FireEvent(Events[i][2].c_str());
	}
	// Test help: press Start every few seconds
	static const bool autoPress = IniInt("Main", "AutoPress", 0) != 0; static DWORD nextPress = GetTickCount() + 8000;
	if (autoPress && !GameProcess && now >= nextPress) { nextPress = now + 4000; FireEvent("onGvrStartPressed"); }
	if (key(VK_ESCAPE) && Window) { Log("Esc: closing"); PostMessageA(GetAncestor(Window, GA_ROOT), WM_CLOSE, 0, 0); }
}

// ---- Sound (GVR's music plug-in uses DirectMusic, which takes over 10 seconds to start on current Windows) ----
static std::string MusicDir, MusicFile;
static long MusicPlay = 0, MusicVolume = 100;

static void UpdateMusic()
{
	static long playing = 0, volume = -1;
	auto mci = [](const std::string& c) { DWORD e = mciSendStringA(c.c_str(), nullptr, 0, nullptr); if (e) Log("music: error %lu from %s", e, c.c_str()); return e == 0; };
	if (MusicPlay != playing)
	{
		playing = MusicPlay; volume = -1;
		if (!playing) mci("close menumusic");
		else if (mci("open \"" + MusicDir + "\\" + MusicFile + "\" type mpegvideo alias menumusic")) mci("play menumusic repeat");
		else playing = MusicPlay = 0;
	}
	if (playing && volume != MusicVolume)
	{
		volume = MusicVolume;
		mci("setaudio menumusic volume to " + std::to_string(max(0L, min(100L, volume)) * 10));
	}
}

// ---- Full screen ----
// The player's DirectDraw renderer never starts in a window wider than 2048 (also why its own -v FULL stays black on such screens).
// So show the menu in the largest 16:9 area up to that width, centred on a black window that covers the screen.
static void MakeBorderless()
{
	static bool done = false; static HWND back = nullptr;
	if (!Window) return;
	HWND frame = GetAncestor(Window, GA_ROOT);
	if (back && GetForegroundWindow() == frame && GetWindow(frame, GW_HWNDNEXT) != back) // Keep the background right behind the menu
		SetWindowPos(back, frame, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
	if (done) return;
	if (!IsWindowVisible(frame)) return;
	done = true;
	if (!GetEnvironmentVariableA("CABINETMENU_FULLSCREEN", nullptr, 0)) return;

	SetMenu(frame, nullptr);
	for (HWND c = GetWindow(frame, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT))
	{
		char n[64] = {}; GetClassNameA(c, n, sizeof n);
		bool bar = !_stricmp(n, "msctls_statusbar32") || !_stricmp(n, "ReBarWindow32") || !_stricmp(n, "ToolbarWindow32") || strstr(n, "CommandBar");
		Log("window child: %s%s", n, bar ? " (hidden)" : "");
		if (bar) ShowWindow(c, SW_HIDE);
	}
	EnumChildWindows(frame, [](HWND c, LPARAM) -> BOOL
	{
		SetWindowLongA(c, GWL_STYLE, GetWindowLongA(c, GWL_STYLE) & ~WS_BORDER);
		SetWindowLongA(c, GWL_EXSTYLE, GetWindowLongA(c, GWL_EXSTYLE) & ~(WS_EX_CLIENTEDGE | WS_EX_STATICEDGE));
		SetWindowPos(c, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
		return TRUE;
	}, 0);

	MONITORINFO m = { sizeof m }; GetMonitorInfoA(MonitorFromWindow(frame, MONITOR_DEFAULTTONEAREST), &m);
	const int sw = m.rcMonitor.right - m.rcMonitor.left, sh = m.rcMonitor.bottom - m.rcMonitor.top;
	int w = min(min(sw, 2048), sh * 16 / 9), h = w * 9 / 16;
	WNDCLASSA wc = {}; wc.lpfnWndProc = DefWindowProcA; wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH); wc.lpszClassName = "CabinetMenuBackground";
	RegisterClassA(&wc);
	back = CreateWindowExA(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, "", WS_POPUP, m.rcMonitor.left, m.rcMonitor.top, sw, sh, nullptr, nullptr, nullptr, nullptr);
	ShowWindow(back, SW_SHOWNOACTIVATE);
	// Don't make it the menu's owner: the player then freezes when it loads the next .am file
	SetWindowLongA(frame, GWL_STYLE, GetWindowLongA(frame, GWL_STYLE) & ~WS_OVERLAPPEDWINDOW);
	SetWindowLongA(frame, GWL_EXSTYLE, GetWindowLongA(frame, GWL_EXSTYLE) & ~(WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE));
	SetWindowPos(frame, HWND_TOP, m.rcMonitor.left + (sw - w) / 2, m.rcMonitor.top + (sh - h) / 2, w, h, SWP_FRAMECHANGED);
	Log("full screen: menu %dx%d on %dx%d", w, h, sw, sh);
}

// ---- Script properties ----
struct Prop { const char* name; int type; long l; const char* s; long* live; };
static long Volume = 50;
static Prop Props[] = {
	{ "AxisX", T_LONG, 0, 0, (long*)&In.x }, { "AxisY", T_LONG, 0, 0, (long*)&In.gas }, { "AxisZ", T_LONG, 0, 0, (long*)&In.brake },
	{ "AxisRawX", T_LONG }, { "AxisRawY", T_LONG }, { "AxisRawZ", T_LONG }, { "AxisMinX", T_LONG }, { "AxisMinY", T_LONG }, { "AxisMinZ", T_LONG },
	{ "AxisMaxX", T_LONG, 100 }, { "AxisMaxY", T_LONG, 100 }, { "AxisMaxZ", T_LONG, 100 }, { "DeltaX", T_LONG }, { "DeltaY", T_LONG },
	{ "SelectionX", T_LONG, 0, 0, &Sel }, { "SelectionY", T_LONG }, { "SelectionRangeX", T_LONG, 0, 0, &SelRange }, { "SelectionRangeY", T_LONG }, { "SelectionFF", T_LONG },
	{ "SpringCenter", T_LONG }, { "SpringForce", T_LONG }, { "SpringRamp", T_LONG }, { "DampenCenter", T_LONG }, { "DampenForce", T_LONG },
	{ "AutoCalibrateSteering", T_BOOL }, { "ResetCalibration", T_BOOL }, { "BadButtonCount", T_LONG },
	{ "IOBoardName", T_STRING }, { "IOBoardVersion", T_STRING }, { "IOBoardMajorVersion", T_LONG }, { "IOBoardMinorVersion", T_LONG }, { "IOBoardProductID", T_LONG },
	{ "DongleRegion", T_STRING }, { "DongleGame", T_STRING }, { "DongleVersion", T_STRING },
	{ "CardDispenserStatus", T_LONG }, { "CardDispenseDispense", T_BOOL }, { "CardDispenserDrop", T_BOOL },
	{ "CoinCount", T_LONG }, { "CoinError", T_LONG }, { "CoinResetCount", T_LONG }, { "MasterVolume", T_LONG, 0, 0, &Volume },
	{ "CabNumber", T_LONG, 1 }, { "IPAddress", T_STRING, 0, "127.0.0.1" }, { "MacAddress", T_STRING, 0, "000000000001" }, { "MacAddresses", T_STRING, 0, "000000000001" },
	{ "NumCabinetsOnLine", T_LONG, 1 }, { "OnLine", T_BOOL }, { "Packet", T_STRING },
	{ "SMARTCARD_READER_AVAILABLE", T_BOOL }, { "SMARTCARD_CONNECTED", T_BOOL }, { "SMARTCARD_CARDID_ENABLED", T_BOOL }, { "SMARTCARD_ISANYCARDINSERTED", T_BOOL },
	{ "SMARTCARD_CARDISREGISTERED", T_BOOL }, { "SMARTCARD_CARDISACTIVATED", T_BOOL }, { "SMARTCARD_CARDISKNOWN", T_BOOL }, { "SMARTCARD_STARTOPERATOR", T_BOOL },
	{ "SMARTCARD_CARDISREGISTERED_NOTACTIVATED", T_BOOL }, { "MotionDetected", T_BOOL },
	{ "FilePlay", T_STRING }, { "MusicDir", T_STRING }, { "MusicFile", T_STRING }, { "MusicPlay", T_BOOL, 0, 0, &MusicPlay }, { "MusicVolume", T_LONG, 0, 0, &MusicVolume },
};
static const size_t PROPS = std::size(Props);
static sGvrPropertyEntry PropEntries[PROPS];

static long GetL(size_t i) { return Props[i].live ? *Props[i].live : Props[i].l; }
static void SetL(size_t i, long v)
{
	(Props[i].live ? *Props[i].live : Props[i].l) = v;
	if (Props[i].live == &SelRange) Sel = v > 2 ? v / 2 : 0;
}
template<size_t I> long PGetL() { return GetL(I); }
template<size_t I> bool PGetB() { return GetL(I) != 0; }
template<size_t I> const char* PGetS() { return Props[I].s ? Props[I].s : ""; }
template<size_t I> void PSetL(long v) { SetL(I, v); }
template<size_t I> void PSetB(bool v) { SetL(I, v); }
template<size_t I> void PSetS(char* v)
{
	if (!v) return;
	if (!strcmp(Props[I].name, "FilePlay")) PlaySoundA(v, nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
	else if (!strcmp(Props[I].name, "MusicDir")) MusicDir = v;
	else if (!strcmp(Props[I].name, "MusicFile")) MusicFile = v;
}

// ---- Script methods ----
union Arg { long l; float f; const char* s; };
static Arg Args[16];
struct Method { const char* name; const char* args; char ret; };
static const Method Methods[] = {
#define M(n, a, r) { n, a, r },
#include "Methods.inc"
};
static const size_t METHODS = std::size(Methods);
static sGvrMethodEntry MethodEntries[METHODS];
static int ArgTypes[METHODS][16];

static bool Is(size_t i, const char* n) { return !strcmp(Methods[i].name, n); }

// Cabinet settings, numbered as in operator.h
static long CabConfig(long f)
{
	switch (f)
	{
	case 0: return 1;                                   // Free play
	case 19: return 0;                                  // Resolution (first in the list)
	case 20: return 1;                                  // Link ID
	case 28: return IniInt("Main", "ForceFeedback", 1);
	case 31: return IniInt("Main", "MPH", 1);
	case 32: return 1;                                  // No high score screens
	}
	return 0;
}
static long CallL(size_t i)
{
	if (Is(i, "CARBON_CABCONFIG_GET_INT")) return CabConfig(Args[0].l);
	if (Is(i, "CARBON_GET_RESOLUTION_WIDTH")) return IniInt("Game", "Width", 0);
	if (Is(i, "CARBON_GET_RESOLUTION_HEIGHT")) return IniInt("Game", "Height", 0);
	if (Is(i, "CARBON_GET_NUMBER_RESOLUTIONS")) return 1;
	if (Is(i, "CARBON_DISABLE_TRACKS_GET_VALUE")) return Args[0].l != 0;   // 1 = enabled. 0 is the career, which needs player accounts
	if (Is(i, "IsButtonDown")) { for (int b = 0; b < B_COUNT; b++) if (Args[0].s && !_stricmp(Args[0].s, ButtonNames[b])) return In.btn[b]; }
	return 0;
}
static const char* CallS(size_t i)
{
	static char b[256];
	if (Is(i, "CARBON_GET_TIMESTAMP"))
	{
		SYSTEMTIME t; GetLocalTime(&t);
		sprintf(b, "%04d-%02d-%02d %02d:%02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond); return b;
	}
	if (Is(i, "CARBON_COINS_TO_CURRENCY")) { sprintf(b, "%ld", Args[0].l); return b; }
	if (Is(i, "CARBON_GET_COUNTRY") || Is(i, "CARBON_GET_ACTUAL_COUNTRY_CODE")) return "US";
	if (Is(i, "AMUSEMENT_CREATE_GAME_RESULT")) { CollectResults(); return "0"; }
	if (Is(i, "AMUSEMENT_GET_GHOST_DATA")) return "none";
	b[0] = 0; return b;
}
static void Trace(size_t i, int argc)
{
	static std::map<size_t, int> seen;
	if (seen[i]++ >= 3) return;
	std::string s;
	for (int a = 0; a < argc && a < (int)strlen(Methods[i].args); a++)
		s += (a ? ", " : "") + (Methods[i].args[a] == 'S' ? "\"" + std::string(Args[a].s ? Args[a].s : "") + "\"" : std::to_string(Args[a].l));
	Log("call %s(%s)", Methods[i].name, s.c_str());
}
template<size_t I> long MCallL(int c) { Trace(I, c); return CallL(I); }
template<size_t I> bool MCallB(int c) { return CallL(I) != 0; }
template<size_t I> float MCallF(int c) { Trace(I, c); return 0.0f; }
template<size_t I> const char* MCallS(int c) { if (strcmp(Methods[I].name, "CARBON_GET_TIMESTAMP")) Trace(I, c); return CallS(I); }
template<size_t I> void MCallV(int c) { Trace(I, c); }

template<size_t I> void FillProp()
{
	auto& p = Props[I];
	void* g = p.type == T_LONG ? (void*)PGetL<I> : p.type == T_BOOL ? (void*)PGetB<I> : (void*)PGetS<I>;
	void* s = p.type == T_LONG ? (void*)PSetL<I> : p.type == T_BOOL ? (void*)PSetB<I> : (void*)PSetS<I>;
	PropEntries[I] = { p.name, p.type, 1 | 4, 0, g, s };
}
template<size_t I> void FillMethod()
{
	auto& m = Methods[I];
	int n = (int)strlen(m.args);
	auto type = [](char c) { return c == 'S' ? T_STRING : c == 'L' ? T_LONG : c == 'F' ? T_FLOAT : c == 'B' ? T_BOOL : T_VOID; };
	for (int a = 0; a < n; a++) ArgTypes[I][a] = type(m.args[a]);
	void* f = m.ret == 'L' ? (void*)MCallL<I> : m.ret == 'B' ? (void*)MCallB<I> : m.ret == 'F' ? (void*)MCallF<I> : m.ret == 'S' ? (void*)MCallS<I> : (void*)MCallV<I>;
	MethodEntries[I] = { m.name, 0, n, f, n ? ArgTypes[I] : nullptr, type(m.ret), n ? Args : nullptr };
}
template<size_t... I> void FillProps(std::index_sequence<I...>) { (FillProp<I>(), ...); }
template<size_t... I> void FillMethods(std::index_sequence<I...>) { (FillMethod<I>(), ...); }

// ---- Exports ----
extern "C" int ZeusInitialize(ZeusMessageSendFN send, HWND window)
{
	Send = send; Window = window;
	// This is the window's thread, ZeusUpdate comes from the drawing thread
	SetTimer(nullptr, 0, 50, [](HWND, UINT, UINT_PTR, DWORD) { MakeBorderless(); UpdateMusic(); });
	Log("ZeusInitialize window=%p", window);
	FillProps(std::make_index_sequence<PROPS>()); FillMethods(std::make_index_sequence<METHODS>());
	auto reg = [](unsigned msg, void* p) { sZeusMessage m = {}; m.msg = msg; m.name = "CabinetMenu"; m.param2 = p; Send(&m); };
	// The player ignores events that weren't registered
	for (int i = 0; i < B_COUNT; i++) for (int e = 0; e < 3; e++)
	{
		static const char* const suffix[] = { "Pressed", "ButtonDown", "ButtonUp" };
		Events[i][e] = std::string("onGvr") + ButtonNames[i] + suffix[e];
		reg(ZEUSGVR_REGISTER_EVENT, (void*)Events[i][e].c_str());
	}
	for (auto& p : PropEntries) reg(ZEUSGVR_REGISTER_PROPERTY, &p);
	for (auto& m : MethodEntries) reg(ZEUSGVR_REGISTER_METHOD, &m);
	return 1;
}
extern "C" int ZeusFinalize() { Log("ZeusFinalize"); return 1; }
extern "C" int ZeusUpdate() { CollectResults(); PollInput(); return 1; }
extern "C" void* ZeusMessageCallback(sZeusMessage*) { return nullptr; }
#pragma comment(lib, "gdi32.lib")
#pragma comment(linker, "/export:ZeusInitialize=_ZeusInitialize")
#pragma comment(linker, "/export:ZeusFinalize=_ZeusFinalize")
#pragma comment(linker, "/export:ZeusUpdate=_ZeusUpdate")
#pragma comment(linker, "/export:ZeusMessageCallback=_ZeusMessageCallback")

// In place of GvrParseXml.dll, which reads the plug-in list from the cabinet's config folder
__declspec(dllexport) int GvrShellGetPlugInList(char** list)
{
	static char name[] = "CabinetMenu";
	list[0] = name; return 1;
}
__declspec(dllexport) void GvrShellDeletePlugInList(char**, int) {}

BOOL APIENTRY DllMain(HMODULE h, DWORD reason, LPVOID)
{
	if (reason != DLL_PROCESS_ATTACH) return TRUE;
	Self = h; DisableThreadLibraryCalls(h);
	char p[MAX_PATH]; GetModuleFileNameA(nullptr, p, MAX_PATH);
	std::string exe = p;
	if (Lower(exe).find("amplayer.exe") == exe.npos) return TRUE;
	BinDir = exe.substr(0, exe.rfind('\\')); RootDir = BinDir.substr(0, BinDir.rfind('\\'));
	IniPath = RootDir + "\\CabinetMenu.ini";
	GameDir = Ini("Game", "Folder", "..");
	if (GameDir.find(':') == GameDir.npos && GameDir.compare(0, 2, "\\\\")) // Relative to the menu folder
	{
		char full[MAX_PATH]; GetFullPathNameA((RootDir + "\\" + GameDir).c_str(), MAX_PATH, full, nullptr); GameDir = full;
	}
	GameExe = GameDir + "\\" + Ini("Game", "Exe", "CarbonRelease.exe");
	Log("command line: %s", GetCommandLineA());

	for (const char* n : { "NumPlayers", "SelectedAI" }) SetStr(n, "1");
	for (const char* n : { "wtf", "AutomatedTest", "PlayerName", "GameMode" }) SetStr(n, "");
	for (const char* n : { "SelectedTrack", "SelectedCar", "SelectedTransmission", "SelectedForceFeedback", "CarCustomized", "CareerNumber", "CareerPath", "CareerIndex",
		"CareerTries", "CareerYear", "CareerLoginContinue", "LoginMethod", "LoginTimeouts", "LobbyTimerAdjustment", "AttractAudioCounter", "GhostUpdated", "GameResultId",
		"FreeGame_Number", "PlayAgain_Number", "LowestMac" }) SetStr(n, "0");
	for (const char* n : { "CustomVinyl", "CustomPaint", "CustomWheels", "CustomBodyKit" }) SetStr(n, "-1");
	SetStr("CommVersion", "1.0.1"); SetStr("MaxLinkId", "1"); SetStr("LowestMacIP", "127.0.0.1"); SetStr("Result_Status", "3");
	SetStr("attractFolder", RootDir); SetStr("selectFolder", RootDir); SetStr("attractName", "CARBON_Attract.am"); SetStr("selectName", "CARBON_Selection.am");
	SetStr("launchFolder", "GAME"); SetStr("launchName", "GAME");
	SetStr("cmd", " " + Ini("Game", "ExtraOptions", ""));
	SetStr("MusicVolume", Ini("Main", "MusicVolume", "80")); SetStr("DisableRestart", "1");
	InstallHooks();
	return TRUE;
}
