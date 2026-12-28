// Claudinho: a little Claude that shows up when a Claude Code session needs you, on the taskbar or in the corner of the screen.
//   claudinho.exe             the program (tray icon, no visible window until it is needed)
//   claudinho.exe --hook      what Claude Code runs: reads the event from stdin, tells the program, leaves at once
//   claudinho.exe --selftest  checks the event logic; exit code 0 = fine
#define UNICODE
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <commdlg.h>
#include <objidl.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>
namespace Gdiplus { using std::min; using std::max; } // its headers want the macros NOMINMAX took away
#include <gdiplus.h>

// ---------------------------------------------------------------- events

enum Event : DWORD { Ask = 1, Clear, Arm, Stopped, Prompted, Ended };

struct Msg // what --hook sends (WM_COPYDATA)
{
    DWORD event, pid;
    BOOL flag; // Stopped: the last message asks something. Ended: forget the session's question too.
    wchar_t session[64], agent[64], tool[64], project[64];
    wchar_t link[80]; // the desktop app's id of the session (local_...), empty in a terminal
};
constexpr ULONG_PTR MsgId = 0x434C4431;

using Fields = std::map<std::wstring, std::wstring>;

/// The top-level strings of a JSON object, and those directly inside "tool_input" (as "tool_input.x").
Fields ReadJson(const std::wstring& s)
{
    Fields out;
    struct Level { wchar_t open; std::wstring name; };
    std::vector<Level> stack;
    std::wstring key;
    for (size_t i = 0; i < s.size(); i++)
    {
        const wchar_t c = s[i];
        if (c == '{' || c == '[') { stack.push_back({ c, key }); key.clear(); }
        else if ((c == '}' || c == ']') && !stack.empty()) stack.pop_back();
        else if (c == '"')
        {
            std::wstring text;
            for (i++; i < s.size() && s[i] != '"'; i++)
            {
                if (s[i] != '\\' || i + 1 >= s.size()) { text += s[i]; continue; }
                const wchar_t e = s[++i];
                if (e == 'u') { text += static_cast<wchar_t>(wcstoul(s.substr(i + 1, 4).c_str(), nullptr, 16)); i += 4; }
                else text += e == 'n' ? L'\n' : e == 't' ? L'\t' : e == 'r' ? L'\r' : e == 'b' || e == 'f' ? L' ' : e;
            }
            if (stack.empty() || stack.back().open != '{') continue;
            const size_t next = s.find_first_not_of(L" \t\r\n", i + 1);
            if (next != std::wstring::npos && s[next] == ':') { key = text; i = next; }
            else if (stack.size() == 1) out[key] = text;
            else if (stack.size() == 2 && stack[1].name == L"tool_input") out[L"tool_input." + key] = text;
        }
    }
    return out;
}

/// The message ends by asking for something: a question, or a request without a question mark ("tell me which"), in English or Portuguese.
/// The rules come from comparing them with real ends of turns; a text can still fool them.
bool EndsAsking(const std::wstring& message)
{
    // What isn't said to the reader goes away: code, headings, quotes, tables, links' addresses.
    std::wstring text;
    bool code = false;
    for (size_t at = 0; at < message.size();)
    {
        size_t end = message.find(L'\n', at);
        if (end == std::wstring::npos) end = message.size();
        auto line = message.substr(at, end - at);
        at = end + 1;
        line.erase(0, std::min(line.find_first_not_of(L" \t\r"), line.size()));
        if (line.starts_with(L"```")) { code = !code; continue; }
        if (code || line.starts_with(L"#") || line.starts_with(L">") || line.starts_with(L"|")) continue;
        for (size_t i = 0; i < line.size(); i++)
        {
            size_t close = std::wstring::npos;
            if (line[i] == '`') close = line.find(L'`', i + 1);
            else if (line[i] == '(' && i && line[i - 1] == ']') close = line.find(L')', i + 1);
            if (close != std::wstring::npos) i = close;
            else text += line[i];
        }
        text += L'\n';
    }
    if (text.size() > 900) text.erase(0, text.size() - 900);

    for (size_t i = text.find(L'?'); i != std::wstring::npos; i = text.find(L'?', i + 1))
    {
        size_t next = i + 1;
        while (next < text.size() && wcschr(L"*_)", text[next])) next++;
        if (next < text.size() && !iswspace(text[next])) continue; // a link, or a question somebody else is quoted asking
        if (next > i + 1 && text[i + 1] != ')' && next < text.size() && text[next] != '\n') continue; // "**Can it be turned off?** Only with...": it answers itself
        return true;
    }

    std::wstring tail = text.substr(text.size() > 450 ? text.size() - 450 : 0);
    CharLowerBuffW(tail.data(), static_cast<DWORD>(tail.size()));
    const auto has = [](const std::wstring& s, std::initializer_list<const wchar_t*> any) { return std::any_of(any.begin(), any.end(), [&](const wchar_t* w) { return s.find(w) != std::wstring::npos; }); };
    for (size_t at = 0; at < tail.size();)
    {
        size_t end = at;
        while (end < tail.size() && tail[end] != '\n' && !(wcschr(L".!;", tail[end]) && (end + 1 == tail.size() || iswspace(tail[end + 1])))) end++;
        const auto s = L" " + tail.substr(at, end - at) + L" ";
        at = end + 1;
        if (has(s, { L" se ", L" caso ", L" if ", L"*se " })
            && !has(s, { L"me diga se", L"me diz se", L"me confirma se", L"me confirme se", L"tell me if", L"let me know if you want me to" })) continue; // "if you want, tell me": nothing waits
        if (has(s, { L" quando ", L"*quando ", L" assim que ", L" depois que ", L" when ", L" once " })) continue; // for later: nothing waits now
        if (has(s, { L"me diga", L"me diz qual", L"me diz se", L"me diz o ", L"me confirma", L"me confirme", L"me responda", L"me responde", L"me fala qual", L"me fale", L"me mande", L"você prefere",
                     L"preciso que você", L"preciso de você", L"preciso da sua", L"preciso do seu", L"aguardo sua", L"aguardo seu", L"aguardo você",
                     L"tell me which", L"tell me what", L"tell me if", L"let me know which", L"let me know if you want me to", L"waiting for you", L"i need you to" })) return true;
    }
    return false;
}

bool ToMsg(Fields& f, bool desktop, Msg& m)
{
    const auto& name = f[L"hook_event_name"];
    if (name == L"PermissionRequest" || name == L"Elicitation") m.event = Ask;
    else if (name == L"PostToolBatch" || name == L"ElicitationResult" || name == L"Interrupt" || name == L"SubagentStop") m.event = Clear;
    else if (name == L"PreToolUse")
    {
        const auto& tool = f[L"tool_name"];
        const auto ends = [&](const wchar_t* with) { return tool.ends_with(with); };
        // A card the tool itself waits on (the "New session" offer, access to an app, a site or a folder).
        if (ends(L"__request_access") || ends(L"__request_directory") || (ends(L"__start_session") && f[L"tool_input.initiation"] == L"offer")) m.event = Ask;
        // The app's "next step" box, or a card of choices drawn in the conversation: they wait when the turn ends.
        else if (!f[L"tool_input.ask"].empty() || f[L"tool_input.widget_code"].find(L"sendPrompt(") != std::wstring::npos) m.event = Arm;
        else return false;
    }
    else if (name == L"Stop") { m.event = Stopped; m.flag = EndsAsking(f[L"last_assistant_message"]); }
    else if (name == L"UserPromptSubmit") m.event = Prompted;
    // The desktop app closes idle sessions by itself ("other"), with their question still on the screen.
    else if (name == L"SessionEnd") { m.event = Ended; m.flag = !desktop || f[L"reason"] != L"other"; }
    else return false;
    const auto put = [](wchar_t (&to)[64], const std::wstring& from) { wcsncpy_s(to, from.c_str(), _TRUNCATE); };
    auto cwd = f[L"cwd"];
    while (!cwd.empty() && wcschr(L"\\/", cwd.back())) cwd.pop_back();
    put(m.session, f[L"session_id"]);
    put(m.agent, f[L"agent_id"]);
    put(m.tool, name == L"Elicitation" ? L"" : f[L"tool_name"]);
    put(m.project, cwd.substr(cwd.find_last_of(L"\\/") + 1));
    return m.session[0] != 0;
}

struct Waiting { std::wstring agent, tool; FILETIME since; };
struct Session
{
    std::wstring project, link;
    ULONGLONG since = 0; // when it began to need you
    std::vector<Waiting> prompts;    // permissions and questions on the screen now
    bool armed = false, asked = false; // the turn will end / ended with a question
    HANDLE process = nullptr;        // the session's claude.exe
    bool Needs() const { return asked || !prompts.empty(); }
};
std::map<std::wstring, Session> g_sessions;

void Tidy()
{
    std::erase_if(g_sessions, [](auto& s) {
        if (s.second.Needs() || s.second.armed) return false;
        if (s.second.process) CloseHandle(s.second.process);
        return true;
    });
}

void Apply(const Msg& m)
{
    auto& s = g_sessions[m.session];
    if (m.project[0]) s.project = m.project;
    if (m.link[0]) s.link = m.link;
    const bool needed = s.Needs();
    const auto resolve = [&](const std::wstring& agent) { std::erase_if(s.prompts, [&](const Waiting& w) { return w.agent == agent; }); };
    switch (m.event)
    {
    case Ask:
    {
        Waiting w{ m.agent, m.tool, {} };
        GetSystemTimeAsFileTime(&w.since);
        s.prompts.push_back(w);
        if (s.process) CloseHandle(s.process);
        s.process = m.pid ? OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, m.pid) : nullptr;
        break;
    }
    case Clear: resolve(m.agent); break;
    case Arm: s.armed = true; break;
    case Stopped: resolve(L""); s.asked = s.armed || m.flag; s.armed = false; break;
    case Prompted: resolve(L""); s.armed = s.asked = false; break;
    case Ended: s.prompts.clear(); s.armed = false; if (m.flag) s.asked = false; break;
    }
    if (!needed && s.Needs()) s.since = GetTickCount64();
    Tidy();
}

/// What no event tells: the session's process ended, or an approved command is already running (its shell has been open for a second).
void Prune()
{
    for (auto& [id, s] : g_sessions)
    {
        if (s.prompts.empty() || !s.process) continue;
        if (WaitForSingleObject(s.process, 0) == WAIT_OBJECT_0) { s.prompts.clear(); continue; }
        // shortcut: only shell commands have a process to look at; another slow tool (MCP) keeps the mascot until it finishes.
        const auto shell = [](const std::wstring& t) { return t == L"Bash" || t == L"PowerShell"; };
        if (std::none_of(s.prompts.begin(), s.prompts.end(), [&](const Waiting& w) { return shell(w.tool); })) continue;
        const DWORD parent = GetProcessId(s.process);
        const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) continue;
        FILETIME now, born, a, b, c;
        GetSystemTimeAsFileTime(&now);
        const auto ticks = [](const FILETIME& f) { return static_cast<int64_t>(f.dwHighDateTime) << 32 | f.dwLowDateTime; };
        PROCESSENTRY32W e{ sizeof e };
        for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e))
        {
            if (e.th32ParentProcessID != parent || (_wcsicmp(e.szExeFile, L"bash.exe") && _wcsicmp(e.szExeFile, L"powershell.exe") && _wcsicmp(e.szExeFile, L"pwsh.exe"))) continue;
            const HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID);
            const bool read = p && GetProcessTimes(p, &born, &a, &b, &c);
            if (p) CloseHandle(p);
            if (!read || ticks(now) - ticks(born) < 10'000'000) continue;
            const auto w = std::find_if(s.prompts.begin(), s.prompts.end(), [&](const Waiting& x) { return shell(x.tool) && ticks(born) > ticks(x.since); });
            if (w != s.prompts.end()) { s.prompts.erase(w); break; }
        }
        CloseHandle(snap);
    }
    Tidy();
}

// ---------------------------------------------------------------- --hook

constexpr wchar_t HostClass[] = L"Claudinho.Host";

int Hook()
{
    const HWND host = FindWindowW(HostClass, nullptr);
    if (!host) return 0; // the program is closed: nothing to do, and Claude never waits
    std::string raw;
    char buffer[65536];
    for (DWORD n = 0; raw.size() < 64u << 20 && ReadFile(GetStdHandle(STD_INPUT_HANDLE), buffer, sizeof buffer, &n, nullptr) && n;) raw.append(buffer, n);
    std::wstring text(MultiByteToWideChar(CP_UTF8, 0, raw.data(), static_cast<int>(raw.size()), nullptr, 0), 0);
    MultiByteToWideChar(CP_UTF8, 0, raw.data(), static_cast<int>(raw.size()), text.data(), static_cast<int>(text.size()));
    auto fields = ReadJson(text);
    wchar_t entry[64]{};
    GetEnvironmentVariableW(L"CLAUDE_CODE_ENTRYPOINT", entry, 64);
    Msg m{};
    if (!ToMsg(fields, wcsstr(entry, L"desktop") != nullptr, m)) return 0;
    GetEnvironmentVariableW(L"CLAUDE_CODE_HOST_SESSION_ID", m.link, 80);
    if (m.event == Ask) // the parent is the session's claude.exe
    {
        const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        PROCESSENTRY32W e{ sizeof e };
        for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e))
            if (e.th32ProcessID == GetCurrentProcessId()) m.pid = e.th32ParentProcessID;
        CloseHandle(snap);
    }
    COPYDATASTRUCT data{ MsgId, sizeof m, &m };
    SendMessageTimeoutW(host, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data), SMTO_ABORTIFHUNG, 500, nullptr);
    return 0;
}

// ---------------------------------------------------------------- drawing (premultiplied BGRA)

struct Canvas
{
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bitmap = nullptr;
    HGDIOBJ old = nullptr;
    uint32_t* px = nullptr;
    int w, h;
    Canvas(int width, int height) : w(width), h(height)
    {
        BITMAPINFO bi{ { sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB } };
        bitmap = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, reinterpret_cast<void**>(&px), nullptr, 0);
        old = SelectObject(dc, bitmap);
    }
    ~Canvas() { SelectObject(dc, old); DeleteObject(bitmap); DeleteDC(dc); }
    Canvas(const Canvas&) = delete;

    void Blend(int x, int y, uint32_t rgb, float a)
    {
        if (!px || x < 0 || y < 0 || x >= w || y >= h || a <= 0) return;
        auto& d = px[y * w + x];
        uint32_t out = 0;
        for (int shift = 0; shift < 32; shift += 8)
        {
            const float s = shift == 24 ? 255.0f : static_cast<float>(rgb >> shift & 255);
            out |= static_cast<uint32_t>(s * a + static_cast<float>(d >> shift & 255) * (1 - a) + 0.5f) << shift;
        }
        d = out;
    }
    void Rect(int x, int y, int cx, int cy, uint32_t rgb)
    {
        for (int j = y; j < y + cy; j++) for (int i = x; i < x + cx; i++) Blend(i, j, rgb, 1);
    }
    void Round(float x, float y, float cx, float cy, float r, uint32_t rgb)
    {
        for (int j = static_cast<int>(y); j < y + cy; j++)
            for (int i = static_cast<int>(x); i < x + cx; i++)
            {
                const float dx = std::max(0.0f, std::abs(i + 0.5f - x - cx / 2) - cx / 2 + r), dy = std::max(0.0f, std::abs(j + 0.5f - y - cy / 2) - cy / 2 + r);
                Blend(i, j, rgb, std::clamp(r - std::sqrt(dx * dx + dy * dy) + 0.5f, 0.0f, 1.0f));
            }
    }
    void Text(const std::wstring& text, RECT r, int size, int weight, uint32_t rgb, UINT format)
    {
        Canvas mask(r.right - r.left, r.bottom - r.top);
        if (!mask.px) return;
        const auto font = CreateFontW(-size, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
        const auto before = SelectObject(mask.dc, font);
        SetTextColor(mask.dc, 0xFFFFFF);
        SetBkMode(mask.dc, TRANSPARENT);
        RECT all{ 0, 0, mask.w, mask.h };
        DrawTextW(mask.dc, text.c_str(), -1, &all, format | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        GdiFlush();
        for (int j = 0; j < mask.h; j++) for (int i = 0; i < mask.w; i++) Blend(r.left + i, r.top + j, rgb, static_cast<float>(mask.px[j * mask.w + i] & 255) / 255);
        SelectObject(mask.dc, before);
        DeleteObject(font);
    }
};

constexpr uint32_t Orange = 0xD97757, Eye = 0x1A1512;
constexpr int GridW = 14, GridH = 9; // the mascot, in units

enum Style { Auto, Classic, Christmas, Party, Halloween, Cool, Music, Photo, StyleCount };
constexpr const wchar_t* StyleNames[] = { L"Automatic (by date)", L"Classic", L"Christmas", L"Party", L"Halloween", L"Sunglasses", L"Headphones", L"Photo..." };
constexpr const wchar_t* StyleKeys[] = { L"auto", L"classic", L"christmas", L"party", L"halloween", L"sunglasses", L"headphones", L"photo" };

/// What Auto means on a day.
Style StyleOn(int month, int day)
{
    if ((month == 12 && day >= 29) || (month == 1 && day <= 2)) return Party;
    if (month == 12) return Christmas;
    if (month == 10 && day >= 20) return Halloween;
    return Classic;
}

struct Pose
{
    int hop = 0, left = 0, right = 0; // in units: up; each arm: -1 up, 0 middle, 1 down
    bool blink = false;
    int lean = 0, frame = -1;         // sideways, in units; the step of what falls or floats around it (-1: nothing)
    bool operator==(const Pose&) const = default;
};

/// Classic: two hops with the arms up, a wave, a blink, a rest; again every 3 seconds. The other styles move their own way.
Pose PoseAt(ULONGLONG ms, Style style)
{
    const int t = static_cast<int>(ms % 3000);
    Pose p;
    p.blink = (t >= 1900 && t < 2020) || (t >= 2140 && t < 2240);
    if (style == Halloween) // floats like a ghost
    {
        const int up[] = { 0, 1, 2, 2, 1, 0 };
        p.hop = up[ms / 250 % 6];
        p.left = p.right = ms / 750 % 2 ? -1 : 0;
        return p;
    }
    if (style == Music) // nods and sways to the beat
    {
        const int beat = static_cast<int>(ms / 250);
        p.hop = beat % 2;
        p.lean = beat / 2 % 4 == 1 ? -1 : beat / 2 % 4 == 3 ? 1 : 0;
        (beat / 2 % 2 ? p.left : p.right) = -1;
        p.frame = static_cast<int>(ms / 100);
        return p;
    }
    if (style == Cool) // too cool to hop: leans and waves
    {
        p.lean = t < 600 ? -1 : t < 1200 ? 1 : 0;
        p.right = t >= 1400 && t < 2200 ? ((t - 1400) / 200 % 2 ? 0 : -2) : 0;
        p.blink = false;
        p.frame = t >= 2400 && t < 2700 ? 1 : 0; // the glint on the lenses
        return p;
    }
    if (t < 720)
    {
        const int phase = t % 360;
        p.hop = phase < 60 ? 1 : phase < 120 ? 2 : phase < 200 ? 3 : phase < 260 ? 2 : phase < 310 ? 1 : 0;
        p.left = p.right = p.hop ? -1 : 0;
    }
    else if (t < 1680) p.right = (t - 720) / 160 % 2 ? 0 : -2;
    if (style == Photo) // small hops, then sways
    {
        p.hop = std::min(p.hop, 1);
        p.lean = t >= 720 && t < 1680 ? ((t - 720) / 160 % 2 ? 1 : -1) : 0;
    }
    if (style == Christmas || style == Party)
    {
        p.hop = std::min(p.hop, 2); // room for the hat
        p.frame = static_cast<int>(ms / 100);
    }
    if (style == Party && t >= 720 && t < 1680) p.left = p.right ? 0 : -2; // both arms, in turns
    return p;
}

/// Pixel art, one character a unit ('.' is nothing); row 0 at y.
void Sprite(Canvas& c, int x, int y, int u, std::initializer_list<const char*> rows)
{
    const auto color = [](char k) -> uint32_t {
        switch (k)
        {
        case 'R': return 0xD63A3A; case 'W': return 0xF7F5EF; case 'P': return 0x7D52C0; case 'Y': return 0xF4C04E;
        case 'B': return 0x4C9BE8; case 'G': return 0x5FC08A; case 'S': return 0xB8BCC4; default: return Eye;
        }
    };
    for (const char* row : rows)
    {
        for (int i = 0; row[i]; i++) if (row[i] != '.') c.Rect(x + i * u, y, u, u, color(row[i]));
        y += u;
    }
}

std::wstring g_photo; // the picture of the Photo style: a copy beside the exe
struct Picture { int w = 0, h = 0; bool round = false; std::vector<uint32_t> px; };

/// An image file, this tall: its middle square, made round when drawn, or all of it when it is a cutout (see-through pixels),
/// up to twice as wide as tall. No pixels when it can't be read.
Picture LoadPicture(const std::wstring& path, int size, bool cutout = true)
{
    Picture out{ size, size, !cutout, {} };
    ULONG_PTR token = 0;
    Gdiplus::GdiplusStartupInput input;
    if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) return out;
    {
        Gdiplus::Bitmap image(path.c_str());
        const int h = static_cast<int>(image.GetHeight()), w = static_cast<int>(image.GetWidth());
        const int side = cutout ? std::min(w, h * 2) : std::min(w, h), tall = cutout ? h : side; // the part of the image used
        if (image.GetLastStatus() == Gdiplus::Ok && side > 0)
        {
            out.w = std::max(1, MulDiv(size, side, tall));
            Gdiplus::Bitmap scaled(out.w, size, PixelFormat32bppARGB);
            Gdiplus::Graphics g(&scaled);
            g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
            g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
            Gdiplus::BitmapData data{};
            Gdiplus::Rect all(0, 0, out.w, size);
            if (g.DrawImage(&image, all, (w - side) / 2, (h - tall) / 2, side, tall, Gdiplus::UnitPixel) == Gdiplus::Ok
                && scaled.LockBits(&all, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &data) == Gdiplus::Ok)
            {
                for (int y = 0; y < size; y++)
                {
                    const auto* row = reinterpret_cast<const uint32_t*>(static_cast<const BYTE*>(data.Scan0) + static_cast<ptrdiff_t>(y) * data.Stride);
                    out.px.insert(out.px.end(), row, row + out.w);
                }
                scaled.UnlockBits(&data);
            }
        }
    }
    Gdiplus::GdiplusShutdown(token);
    if (cutout && std::all_of(out.px.begin(), out.px.end(), [](uint32_t px) { return px >> 24 == 255; })) return LoadPicture(path, size, false);
    return out;
}

/// The Photo style's picture for a mascot of this unit, kept until another is needed.
const Picture& PhotoFor(int u)
{
    static Picture picture;
    static std::wstring from;
    if (picture.h != 13 * u || from != g_photo) { picture = LoadPicture(g_photo, 13 * u); from = g_photo; }
    return picture;
}
/// How wide the mascot is in a style.
int MascotWidth(int u, Style style) { return style == Photo ? std::max(GridW * u, PhotoFor(u).w) : GridW * u; }

/// The mascot with its style. (x, y): the top left of its body at rest; it may use 4 units above that.
void Mascot(Canvas& c, int x, int y, int u, const Pose& p, Style style)
{
    if (p.frame >= 0 && (style == Christmas || style == Party)) // snow or confetti behind it, from 4 units above to its feet
    {
        const uint32_t confetti[] = { 0xF4C04E, 0x4C9BE8, 0x5FC08A, 0xE86A92 };
        const int tall = (GridH + 4) * u, size = std::max(2, u * 2 / 3);
        for (int i = 0; i < 7; i++)
        {
            const int fall = (p.frame * u / (style == Party ? 2 : 3) + i * tall * 3 / 7) % tall, sway = (p.frame / 4 + i) % 4 == 1 ? u / 2 : 0;
            c.Rect(x + i * 2 * u + u / 2 + sway, y - 4 * u + fall, size, size, style == Party ? confetti[i % 4] : 0xF7F5EF);
        }
    }
    x += p.lean * u;
    y -= p.hop * u;
    if (style == Photo)
    {
        const auto& picture = PhotoFor(u);
        if (!picture.px.empty())
        {
            const float r = picture.h / 2.0f;
            x += (MascotWidth(u, style) - picture.w) / 2;
            y -= 4 * u; // its feet where the mascot's are
            for (int j = 0; j < picture.h; j++) for (int i = 0; i < picture.w; i++)
            {
                const uint32_t px = picture.px[static_cast<size_t>(j) * picture.w + i];
                c.Blend(x + i, y + j, px, static_cast<float>(px >> 24) / 255 * (picture.round ? std::clamp(r - std::hypot(i + 0.5f - r, j + 0.5f - r) + 0.5f, 0.0f, 1.0f) : 1));
            }
            return;
        }
    }
    c.Rect(x + 2 * u, y, 10 * u, 7 * u, Orange);
    c.Rect(x, y + (3 + p.left) * u, 2 * u, 2 * u, Orange);
    c.Rect(x + 12 * u, y + (3 + p.right) * u, 2 * u, 2 * u, Orange);
    for (const int leg : { 3, 5, 8, 10 }) c.Rect(x + leg * u, y + 7 * u, u, 2 * u, Orange);
    for (const int eye : { 4, 9 }) c.Rect(x + eye * u, y + (p.blink ? 3 : 2) * u, u, p.blink ? std::max(1, u / 2) : 2 * u, Eye);
    switch (style)
    {
    case Christmas: Sprite(c, x, y - 3 * u, u, { ".....RRRR.....", "...RRRRRRRR...", "..RRRRRRRRRWW.", ".WWWWWWWWWWWW." }); break;
    case Party: Sprite(c, x, y - 4 * u, u, { "......YY......", "......BB......", ".....BYBB.....", "....BBBYBB...." }); break;
    case Halloween: Sprite(c, x, y - 3 * u, u, { "......PPP.....", ".....PPPP.....", "....YYYYYY....", ".PPPPPPPPPPPP." }); break;
    case Cool: Sprite(c, x, y + 2 * u, u, { "..KKKKKKKKKK..", "...KKK..KKK..." }); if (p.frame > 0) Sprite(c, x, y + 2 * u, u, { "...W....W....." }); break;
    case Music:
        Sprite(c, x, y - u, u, { "..SSSSSSSSSS..", ".S..........S.", ".BB........BB.", ".BB........BB." });
        if (p.frame >= 0) // a note goes up on each side, in turns
        {
            const int step = p.frame % 20, up = step % 10 / 3;
            Sprite(c, x + (step < 10 ? 11 : 0) * u, y - (2 + up) * u + p.hop * u, u, { ".Y", "YY" });
        }
        break;
    default: break;
    }
}

// ---------------------------------------------------------------- the window

enum class Phase { Hidden, In, Shown, Out };
constexpr UINT WmTray = WM_APP + 1, AnimTimer = 1, TestTimer = 2;
constexpr int InMs = 420, OutMs = 220;
constexpr wchar_t MascotClass[] = L"Claudinho.Mascot", TestSession[] = L"*test*";
constexpr wchar_t RunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
enum Command { CmdTaskbar = 1, CmdCard, CmdTest, CmdDismiss, CmdStartup, CmdExit, CmdMove, CmdPlace, CmdStyle = 100 };

HINSTANCE g_instance;
HWND g_host, g_window;
UINT g_taskbarCreated;
std::wstring g_exe, g_ini;
Style g_style = Auto; // the one chosen
bool g_cardMode, g_card; // the mode chosen; what is on the screen now (a full taskbar falls back to the card)
Phase g_phase = Phase::Hidden;
ULONGLONG g_since, g_checked;
POINT g_at;
POINT g_placed{ -1, -1 };     // where the taskbar has it
int g_place;                  // where it was left, in dips: from the left end (> 0) or from the notification area (< 0); 0: just after the icons
LONG g_end;                   // where the notification area begins
bool g_pressed, g_dragging;
LONG g_grabX, g_dragX;
int g_dpi = 96;
std::wstring g_drawn;

int Px(int dips) { return MulDiv(dips, g_dpi, 96); }

Style Today()
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    return g_style == Auto ? StyleOn(t.wMonth, t.wDay) : g_style;
}

bool Animated()
{
    BOOL on = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
    return on;
}

SIZE WindowSize(HWND taskbar)
{
    if (g_card) return { Px(340), Px(84) };
    RECT r{};
    GetClientRect(taskbar, &r);
    return { MascotWidth(Px(3), Today()) + 2 * Px(3), r.bottom };
}

/// The free x nearest to the one wanted, for something this wide between lo and hi, a gap away from everything blocked; -1: no room.
LONG NearestFree(LONG wanted, LONG width, LONG lo, LONG hi, LONG gap, const std::vector<RECT>& blocked)
{
    std::vector<LONG> tries{ std::clamp(wanted, lo, std::max(lo, hi - width)) };
    for (const auto& b : blocked) { tries.push_back(b.right + gap); tries.push_back(b.left - gap - width); }
    LONG best = -1;
    for (const LONG x : tries)
        if (x >= lo && x + width <= hi && (best < 0 || std::abs(x - wanted) < std::abs(best - wanted))
            && std::none_of(blocked.begin(), blocked.end(), [&](const RECT& b) { return x < b.right + gap && x + width > b.left - gap; })) best = x;
    return best;
}

/// A free place on the taskbar: where it is dragged or was left, else just after the apps' icons. Never over the icons, the
/// notification area or another program's window (KosBar's parts). The parts come from KosBar's Look and TasksRun.
bool FindSpot(HWND taskbar, POINT& at)
{
    RECT bar{};
    if (!taskbar || !IsWindowVisible(taskbar) || !GetClientRect(taskbar, &bar) || bar.bottom > bar.right) return false;
    const auto box = [&](HWND child) {
        RECT r{};
        if (child && GetWindowRect(child, &r)) MapWindowPoints(nullptr, taskbar, reinterpret_cast<POINT*>(&r), 2);
        return r;
    };
    const auto child = [&](const wchar_t* cls) { return box(FindWindowExW(taskbar, nullptr, cls, nullptr)); };
    const RECT start = child(L"Start"), buttons = child(L"ReBarWindow32"), tray = child(L"TrayNotifyWnd");
    if (start.right <= start.left) return false;
    LONG left = start.left, right = std::max(start.right, buttons.right);
    if (start.left - bar.left >= start.right - start.left) right = std::max(right, bar.right - start.left); // centred icons: as far on the other side
    const LONG gap = Px(8), width = WindowSize(taskbar).cx, end = tray.right > tray.left ? tray.left : bar.right;
    std::vector<RECT> blocked{ { left, 0, right, bar.bottom } };
    DWORD explorer = 0;
    GetWindowThreadProcessId(taskbar, &explorer);
    for (HWND c = nullptr; (c = FindWindowExW(taskbar, c, nullptr, nullptr)) != nullptr;)
    {
        DWORD pid = 0;
        GetWindowThreadProcessId(c, &pid);
        if (pid != explorer && pid != GetCurrentProcessId() && IsWindowVisible(c)) blocked.push_back(box(c));
    }
    const LONG wanted = g_dragging ? g_dragX : g_place > 0 ? Px(g_place) : g_place < 0 ? end + Px(g_place) : right + gap;
    const LONG x = NearestFree(wanted, width, gap, end - gap, gap, blocked);
    if (x < 0) return false;
    at = { x, 0 };
    g_end = end;
    return true;
}

POINT CardSpot()
{
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const SIZE s = WindowSize(nullptr);
    return { work.right - s.cx - Px(16), work.bottom - s.cy - Px(16) };
}

std::wstring What(const Session& s)
{
    if (s.prompts.empty()) return L"asked you a question";
    const auto& tool = s.prompts.back().tool;
    if (tool == L"AskUserQuestion") return L"asked you a question";
    if (tool == L"ExitPlanMode") return L"wants you to approve the plan";
    if (tool.empty() || tool.ends_with(L"__start_session")) return L"needs an answer";
    if (tool.ends_with(L"__request_access") || tool.ends_with(L"__request_directory")) return L"asks for access";
    return L"asks for permission: " + tool;
}

void Draw(const Pose& pose, float shown)
{
    std::vector<const Session*> needy;
    for (const auto& [id, s] : g_sessions) if (s.Needs()) needy.push_back(&s);
    static std::wstring detail; // both stay as they were while it goes away
    static size_t count;
    if (!needy.empty()) { count = needy.size(); detail.clear(); }
    if (needy.size() == 1) detail = (needy[0]->project.empty() ? L"" : needy[0]->project + L" · ") + What(*needy[0]);
    else for (const auto* s : needy) detail += (detail.empty() ? L"" : L", ") + s->project;
    DWORD light = 0, size = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);

    const HWND taskbar = g_card ? nullptr : GetParent(g_window);
    const SIZE s = WindowSize(taskbar);
    wchar_t now[128];
    swprintf_s(now, L"%d %d %d %d %d %d %d %zu %ld %ld %ld %ld %lu ", Today(), pose.lean * 1000 + pose.frame, pose.hop, pose.left, pose.right, pose.blink, static_cast<int>(shown * 1000), count, s.cx, s.cy, g_at.x, g_at.y, light);
    if (g_drawn == now + detail) return; // the same picture: nothing to do
    g_drawn = now + detail;

    Canvas c(s.cx, s.cy);
    if (!c.px) return;
    POINT at = g_at;
    BYTE alpha = 255;
    if (g_card)
    {
        const uint32_t back = light ? 0xFAF9F5 : 0x262624, line = light ? 0xD8D5CC : 0x45443F, ink = light ? 0x1F1E1D : 0xFAF9F5, soft = light ? 0x5E5D59 : 0xB5B2A8;
        const float w = static_cast<float>(s.cx), h = static_cast<float>(s.cy), r = static_cast<float>(Px(10));
        c.Round(0, 0, w, h, r, line);
        c.Round(1, 1, w - 2, h - 2, r - 1, back);
        const int u = Px(4), x = Px(18) + MascotWidth(u, Today()) + Px(16);
        Mascot(c, Px(18), s.cy - (GridH + 3) * u, u, pose, Today());
        const std::wstring title = count > 1 ? std::to_wstring(count) + L" sessions need you" : L"Claude needs you";
        c.Text(title, { x, Px(18), s.cx - Px(12), Px(42) }, Px(15), FW_SEMIBOLD, ink, DT_LEFT);
        c.Text(detail, { x, Px(42), s.cx - Px(12), Px(64) }, Px(13), FW_NORMAL, soft, DT_LEFT);
        at.y += static_cast<LONG>((1 - shown) * static_cast<float>(Px(40)));
        alpha = static_cast<BYTE>(std::clamp(shown, 0.0f, 1.0f) * 255);
    }
    else
    {
        // Comes in from the edge of the screen the taskbar is on, inside its own window.
        RECT bar{};
        GetWindowRect(taskbar, &bar);
        MONITORINFO mi{ sizeof mi };
        GetMonitorInfoW(MonitorFromWindow(taskbar, MONITOR_DEFAULTTONEAREST), &mi);
        const bool top = bar.top <= mi.rcMonitor.top;
        const int u = Px(3), away = static_cast<int>((1 - shown) * static_cast<float>(s.cy)) * (top ? -1 : 1);
        Mascot(c, u, s.cy - (GridH + 1) * u - u / 2 + away, u, pose, Today());
        if (count > 1)
        {
            const int d = Px(16), bx = s.cx - d, by = Px(3) + away;
            c.Round(static_cast<float>(bx), static_cast<float>(by), static_cast<float>(d), static_cast<float>(d), d / 2.0f, 0xFAF9F5);
            c.Text(std::to_wstring(std::min<size_t>(count, 9)), { bx, by, bx + d, by + d }, Px(11), FW_BOLD, Eye, DT_CENTER);
        }
    }
    // Every pixel takes the mouse, also between the legs: alpha 1 is invisible but is there.
    for (int i = 0; i < c.w * c.h; i++) if (!(c.px[i] >> 24)) c.px[i] = g_card ? 0 : 0x01000000;
    POINT zero{};
    SIZE area = s;
    BLENDFUNCTION blend{ AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA };
    if (!g_card && (g_placed.x != at.x || g_placed.y != at.y))
    {
        SetWindowPos(g_window, HWND_TOP, at.x, at.y, s.cx, s.cy, SWP_NOACTIVATE);
        g_placed = at;
    }
    UpdateLayeredWindow(g_window, nullptr, g_card ? &at : nullptr, &area, c.dc, &zero, 0, &blend, ULW_ALPHA);
}

void Remove()
{
    if (g_window && IsWindow(g_window)) DestroyWindow(g_window);
    g_window = nullptr;
    g_drawn.clear();
    g_placed = { -1, -1 };
    g_pressed = g_dragging = false;
}

void Create()
{
    Remove();
    const HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    g_card = false;
    g_dpi = taskbar ? static_cast<int>(GetDpiForWindow(taskbar)) : 96;
    if (g_dpi <= 0) g_dpi = 96;
    g_card = g_cardMode || !FindSpot(taskbar, g_at);
    if (!g_card) // a child of the taskbar made by this process: none of this code runs inside Explorer
        g_window = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_NOPARENTNOTIFY, MascotClass, L"Claudinho", WS_CHILD | WS_CLIPSIBLINGS, g_at.x, g_at.y, 1, 1, taskbar, nullptr, g_instance, nullptr);
    if (!g_window)
    {
        g_card = true;
        g_dpi = static_cast<int>(GetDpiForSystem());
        g_at = CardSpot();
        g_window = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, MascotClass, L"Claudinho", WS_POPUP, g_at.x, g_at.y, 1, 1, nullptr, nullptr, g_instance, nullptr);
    }
}

/// Another program's child starts below the taskbar's own drawing, and Explorer or KosBar may put theirs above again.
void Raise() { if (!g_card) SetWindowPos(g_window, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); }

void Tick();

/// The sessions changed: come in, go away, or stay.
void Update()
{
    const bool needed = g_dragging || std::any_of(g_sessions.begin(), g_sessions.end(), [](const auto& s) { return s.second.Needs(); });
    if (needed && (g_phase == Phase::Hidden || g_phase == Phase::Out))
    {
        Create();
        Raise();
        g_phase = Phase::In;
        g_since = g_checked = GetTickCount64();
        SetTimer(g_host, AnimTimer, Animated() ? 33 : 250, nullptr);
        Tick();
    }
    else if (!needed && (g_phase == Phase::In || g_phase == Phase::Shown))
    {
        g_phase = Phase::Out;
        g_since = GetTickCount64();
    }
}

void Tick()
{
    if (g_phase == Phase::Hidden) return;
    const auto now = GetTickCount64();
    const bool animated = Animated();
    if (now - g_checked >= 250)
    {
        g_checked = now;
        Prune();
        Update();
        if (!IsWindow(g_window)) Create(); // Explorer closed
        else if (g_card) g_at = CardSpot();
        else if (!FindSpot(GetParent(g_window), g_at)) Create();
        Raise();
    }
    const auto t = static_cast<float>(now - g_since);
    float shown = 1;
    if (g_phase == Phase::In)
    {
        const float x = std::min(1.0f, t / InMs) - 1;
        shown = 1 + 2.2f * x * x * x + 1.2f * x * x; // a little past the end, and back
        if (t >= InMs) { g_phase = Phase::Shown; g_since = now; shown = 1; }
    }
    if (g_phase == Phase::Out)
    {
        shown = 1 - std::min(1.0f, t / OutMs);
        if (t >= OutMs || !animated) { KillTimer(g_host, AnimTimer); Remove(); g_phase = Phase::Hidden; return; }
    }
    if (!animated) shown = 1;
    Draw(animated && g_phase == Phase::Shown ? PoseAt(now - g_since, Today()) : Pose{}, shown);
    QUERY_USER_NOTIFICATION_STATE state{};
    const bool game = g_card && SUCCEEDED(SHQueryUserNotificationState(&state)) && state == QUNS_RUNNING_D3D_FULL_SCREEN; // a card would take it out of full screen
    if (game == (IsWindowVisible(g_window) != 0)) ShowWindow(g_window, game ? SW_HIDE : SW_SHOWNOACTIVATE);
}

// ---------------------------------------------------------------- tray icon, menu, clicks

HICON TrayIcon()
{
    const int size = GetSystemMetrics(SM_CXSMICON), u = std::max(1, size / GridW);
    Canvas c(size, size);
    if (c.px) Mascot(c, (size - GridW * u) / 2, (size - GridH * u) / 2, u, {}, Classic);
    const HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO info{ TRUE, 0, 0, mask, c.bitmap };
    const HICON icon = CreateIconIndirect(&info);
    DeleteObject(mask);
    return icon;
}

void AddTray()
{
    static const HICON icon = TrayIcon();
    NOTIFYICONDATAW n{ sizeof n, g_host, 1, NIF_ICON | NIF_MESSAGE | NIF_TIP, WmTray, icon, L"Claudinho" };
    Shell_NotifyIconW(NIM_ADD, &n);
}

bool StartsWithWindows() { return RegGetValueW(HKEY_CURRENT_USER, RunKey, L"Claudinho", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS; }

/// The link that opens a session in the app; empty for anything that isn't one of its ids (any program can send an event).
std::wstring SessionLink(const std::wstring& id)
{
    if (!id.starts_with(L"local_") || id.size() < 7) return L"";
    for (const wchar_t c : id.substr(6)) if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && c != '-') return L"";
    return L"claude://code/continue?session=" + id;
}

/// The app comes to the front, on the session that has been waiting the longest.
void OpenClaude()
{
    const Session* oldest = nullptr;
    for (const auto& [id, s] : g_sessions) if (s.Needs() && (!oldest || s.since < oldest->since)) oldest = &s;
    if (const auto link = oldest ? SessionLink(oldest->link) : L""; !link.empty()) ShellExecuteW(nullptr, L"open", link.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    HWND found = nullptr;
    EnumWindows([](HWND w, LPARAM out) -> BOOL {
        wchar_t cls[64]{}, path[MAX_PATH]{};
        GetClassNameW(w, cls, 64);
        if (!IsWindowVisible(w) || wcscmp(cls, L"Chrome_WidgetWin_1") || !GetWindowTextLengthW(w)) return TRUE;
        DWORD pid = 0, size = MAX_PATH;
        GetWindowThreadProcessId(w, &pid);
        const HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        const bool read = p && QueryFullProcessImageNameW(p, 0, path, &size);
        if (p) CloseHandle(p);
        const wchar_t* name = wcsrchr(path, L'\\');
        if (!read || !name || _wcsicmp(name + 1, L"claude.exe")) return TRUE;
        *reinterpret_cast<HWND*>(out) = w;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&found));
    if (!found) { ShellExecuteW(nullptr, L"open", L"claude://", nullptr, nullptr, SW_SHOWNORMAL); return; }
    if (IsIconic(found)) ShowWindow(found, SW_RESTORE);
    SetForegroundWindow(found);
}

void Forget() { for (auto& [id, s] : g_sessions) { s.prompts.clear(); s.asked = false; } Tidy(); Update(); }

/// Asks for a picture and keeps a copy of it: moving or deleting the original changes nothing.
bool ChoosePhoto()
{
    wchar_t file[MAX_PATH]{};
    OPENFILENAMEW o{ sizeof o };
    o.hwndOwner = g_host;
    o.lpstrFilter = L"Images\0*.png;*.jpg;*.jpeg;*.bmp;*.gif\0";
    o.lpstrFile = file;
    o.nMaxFile = MAX_PATH;
    o.lpstrTitle = L"Choose a photo for Claudinho";
    o.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&o)) return false;
    // A new name each time: the drawing sees that it is another picture.
    const auto copy = g_exe.substr(0, g_exe.find_last_of(L'\\') + 1) + L"photo-" + std::to_wstring(GetTickCount64());
    if (LoadPicture(file, 16).px.empty() || !CopyFileW(file, copy.c_str(), FALSE))
    {
        MessageBoxW(g_host, L"This image can't be used. Try a PNG or JPG.", L"Claudinho", MB_ICONWARNING);
        return false;
    }
    if (!g_photo.empty()) DeleteFileW(g_photo.c_str());
    g_photo = copy;
    WritePrivateProfileStringW(L"claudinho", L"photo", copy.substr(copy.find_last_of(L'\\') + 1).c_str(), g_ini.c_str());
    return true;
}

void Run(int command)
{
    if (command == CmdStyle + int{ Photo } && !ChoosePhoto()) return;
    if (command >= CmdStyle && command < CmdStyle + int{ StyleCount })
    {
        g_style = static_cast<Style>(command - CmdStyle);
        WritePrivateProfileStringW(L"claudinho", L"style", StyleKeys[g_style], g_ini.c_str());
        command = CmdTest; // shows it
    }
    switch (command)
    {
    case CmdTaskbar:
    case CmdCard:
        g_cardMode = command == CmdCard;
        WritePrivateProfileStringW(L"claudinho", L"mode", g_cardMode ? L"notification" : L"taskbar", g_ini.c_str());
        if (g_phase != Phase::Hidden) { Create(); Tick(); }
        break;
    case CmdTest: g_sessions[TestSession].project = L"test"; g_sessions[TestSession].asked = true; Update(); SetTimer(g_host, TestTimer, 6000, nullptr); break;
    case CmdMove: Run(CmdTest); SetTimer(g_host, TestTimer, 30000, nullptr); break; // time to drag it
    case CmdPlace:
        g_place = 0;
        WritePrivateProfileStringW(L"claudinho", L"place", nullptr, g_ini.c_str());
        Run(CmdTest);
        break;
    case CmdDismiss: Forget(); break;
    case CmdStartup:
        if (StartsWithWindows()) RegDeleteKeyValueW(HKEY_CURRENT_USER, RunKey, L"Claudinho");
        else
        {
            const auto value = L"\"" + g_exe + L"\"";
            RegSetKeyValueW(HKEY_CURRENT_USER, RunKey, L"Claudinho", REG_SZ, value.c_str(), static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
        }
        break;
    case CmdExit: DestroyWindow(g_host); break;
    }
}

void Menu()
{
    const HMENU menu = CreatePopupMenu();
    if (g_phase != Phase::Hidden) { AppendMenuW(menu, 0, CmdDismiss, L"Dismiss"); AppendMenuW(menu, MF_SEPARATOR, 0, nullptr); }
    AppendMenuW(menu, 0, CmdTaskbar, L"Show on the taskbar");
    AppendMenuW(menu, 0, CmdCard, L"Show as a notification");
    CheckMenuRadioItem(menu, CmdTaskbar, CmdCard, g_cardMode ? CmdCard : CmdTaskbar, MF_BYCOMMAND);
    if (!g_cardMode)
    {
        AppendMenuW(menu, 0, CmdMove, L"Move (drag the mascot)");
        if (g_place) AppendMenuW(menu, 0, CmdPlace, L"Back to the default place");
    }
    const HMENU styles = CreatePopupMenu(); // goes with the menu
    for (int i = 0; i < StyleCount; i++) AppendMenuW(styles, 0, CmdStyle + i, StyleNames[i]);
    CheckMenuRadioItem(styles, CmdStyle, CmdStyle + int{ StyleCount } - 1, CmdStyle + int{ g_style }, MF_BYCOMMAND);
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(styles), L"Style");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, 0, CmdTest, L"Test");
    AppendMenuW(menu, StartsWithWindows() ? MF_CHECKED : 0, CmdStartup, L"Start with Windows");
    AppendMenuW(menu, 0, CmdExit, L"Exit");
    POINT at;
    GetCursorPos(&at);
    SetForegroundWindow(g_host); // the menu closes on a click elsewhere only this way
    const int command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, 0, g_host, nullptr);
    DestroyMenu(menu);
    Run(command);
}

LRESULT CALLBACK MascotProc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    const int x = GET_X_LPARAM(lp);
    if (m == WM_LBUTTONDOWN)
    {
        g_pressed = true;
        g_grabX = x;
        SetCapture(w);
        return 0;
    }
    if (m == WM_MOUSEMOVE && g_pressed && !g_card)
    {
        if (!g_dragging && std::abs(x - g_grabX) < GetSystemMetrics(SM_CXDRAG) + 2) return 0;
        g_dragging = true;
        SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
        POINT at{ x - g_grabX, 0 };
        MapWindowPoints(w, GetParent(w), &at, 1);
        g_dragX = at.x;
        if (FindSpot(GetParent(w), g_at)) Tick();
        return 0;
    }
    if (m == WM_LBUTTONUP && g_pressed)
    {
        const bool dragged = g_dragging;
        if (dragged) // kept from the end it is nearer to: a change of resolution leaves it there
        {
            const LONG fromEnd = g_at.x - g_end;
            g_place = MulDiv(g_at.x < -fromEnd ? g_at.x : fromEnd, 96, g_dpi);
            WritePrivateProfileStringW(L"claudinho", L"place", std::to_wstring(g_place).c_str(), g_ini.c_str());
        }
        ReleaseCapture();
        if (!dragged) OpenClaude();
        return 0;
    }
    if (m == WM_CAPTURECHANGED) { g_pressed = g_dragging = false; Update(); return 0; } // dropped, or taken away: back to where it is kept
    if (m == WM_RBUTTONUP) { PostMessageW(g_host, WmTray, 0, WM_RBUTTONUP); return 0; }
    return DefWindowProcW(w, m, wp, lp);
}

LRESULT CALLBACK HostProc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == g_taskbarCreated && m) { AddTray(); return 0; }
    switch (m)
    {
    case WM_COPYDATA:
    {
        const auto data = reinterpret_cast<const COPYDATASTRUCT*>(lp);
        if (data->dwData != MsgId || data->cbData != sizeof(Msg)) return FALSE;
        Msg msg = *static_cast<const Msg*>(data->lpData); // any program can send this: end every string
        for (auto* s : { msg.session, msg.agent, msg.tool, msg.project }) s[63] = 0;
        msg.link[79] = 0;
        Apply(msg);
        SetTimer(w, 3, USER_TIMER_MINIMUM, nullptr); // draws after the answer: the hook doesn't wait for Explorer
        return TRUE;
    }
    case WM_TIMER:
        if (wp == AnimTimer) Tick();
        else if (wp == TestTimer && g_pressed) return 0; // still being moved
        else if (wp == TestTimer) { KillTimer(w, wp); g_sessions[TestSession].asked = false; Tidy(); Update(); }
        else { KillTimer(w, wp); Update(); }
        return 0;
    case WmTray:
        if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_LBUTTONUP) Menu();
        return 0;
    case WM_DESTROY:
    {
        Remove();
        NOTIFYICONDATAW n{ sizeof n, w, 1 };
        Shell_NotifyIconW(NIM_DELETE, &n);
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(w, m, wp, lp);
}

// ---------------------------------------------------------------- --selftest

int SelfTest()
{
    int line = 0;
    const auto send = [](const wchar_t* json, bool desktop = true) { auto f = ReadJson(json); Msg m{}; if (ToMsg(f, desktop, m)) Apply(m); };
    const auto needy = [] { return std::count_if(g_sessions.begin(), g_sessions.end(), [](const auto& s) { return s.second.Needs(); }); };
#define CHECK(x) if (!(x) && !line) line = __LINE__
    const wchar_t* askA = LR"({"session_id":"a","cwd":"C:\\x\\Proj\u00e9","hook_event_name":"PermissionRequest","tool_name":"Bash","tool_input":{"command":"echo \"}\"","session_id":"z"}})";
    const wchar_t* batchA = LR"({"session_id":"a","hook_event_name":"PostToolBatch","tool_calls":[{"session_id":"z"}]})";
    send(askA);
    CHECK(needy() == 1 && g_sessions[L"a"].project == L"Projé" && g_sessions[L"a"].prompts[0].tool == L"Bash");
    send(LR"({"session_id":"b","hook_event_name":"PermissionRequest","tool_name":"AskUserQuestion"})");
    CHECK(needy() == 2); // two sessions: one answered, the other still waits
    send(batchA);
    CHECK(needy() == 1 && g_sessions.count(L"b"));
    send(LR"({"session_id":"b","hook_event_name":"Interrupt"})");
    CHECK(g_sessions.empty());
    send(LR"({"session_id":"a","agent_id":"sub","hook_event_name":"PermissionRequest","tool_name":"Bash"})");
    send(batchA);
    CHECK(needy() == 1); // the subagent's prompt isn't the main conversation's
    send(LR"({"session_id":"a","agent_id":"sub","hook_event_name":"SubagentStop"})");
    CHECK(needy() == 0);
    send(LR"({"session_id":"a","hook_event_name":"Stop","last_assistant_message":"Posso continuar?"})");
    CHECK(needy() == 1);
    send(LR"({"session_id":"a","hook_event_name":"SessionEnd","reason":"other"})");
    CHECK(needy() == 1); // the desktop app put the idle session to sleep: the question is still there
    send(LR"({"session_id":"a","hook_event_name":"UserPromptSubmit","prompt":"sim"})");
    CHECK(g_sessions.empty());
    send(LR"({"session_id":"a","hook_event_name":"Stop","last_assistant_message":"Veja http://x/?a=1 e pronto."})");
    CHECK(needy() == 0);
    for (const auto* yes : { L"Posso continuar?", L"**Qual você prefere?**", L"Quer que eu faça (só isso)?\n\nNão testei no celular.", L"Me diga qual dos dois apagou.", L"1. Cupom A ou B?\n2. Faço agora?", L"Tell me which one to keep.", L"Should I go on?" })
        CHECK(EndsAsking(yes));
    for (const auto* no : { L"Feito.", L"**Existe forma de desligar?** Só atacando o Windows.", L"## Por quê?\nPorque sim.", L"Se quiser, me avise que eu refaço.", L"Rodei `x ? y : z`.", L"```\na ? \n```\nPronto.", L"Te aviso quando terminar.", L"Pedi para ele me avisar quando acabar.", L"Quando terminar de testar, me diga o que ajustar ou mande juntar.", L"Pronto. Quando tiver feito, me avise.", L"Done. When you finish, tell me what to change.", L"" })
        CHECK(!EndsAsking(no));
    send(LR"({"session_id":"a","hook_event_name":"PreToolUse","tool_name":"mcp__ccd_turn__wrap_up","tool_input":{"ask":"Qual?","recap":"r"}})");
    CHECK(needy() == 0); // only when the turn ends
    send(batchA);
    send(LR"({"session_id":"a","hook_event_name":"Stop","last_assistant_message":"Feito."})");
    CHECK(needy() == 1);
    send(LR"({"session_id":"a","hook_event_name":"SessionEnd","reason":"other"})", false);
    CHECK(g_sessions.empty());
    CHECK(StyleOn(12, 25) == Christmas && StyleOn(12, 31) == Party && StyleOn(1, 1) == Party && StyleOn(1, 3) == Classic && StyleOn(10, 31) == Halloween);
    send(LR"({"session_id":"a","hook_event_name":"PreToolUse","tool_name":"mcp__ccd_session__start_session","tool_input":{"initiation":"user_asked"}})");
    CHECK(needy() == 0);
    send(LR"({"session_id":"a","hook_event_name":"PreToolUse","tool_name":"mcp__ccd_session__start_session","tool_input":{"initiation":"offer"}})");
    CHECK(needy() == 1);
    send(batchA);
    CHECK(needy() == 0);
    send(LR"({"session_id":"a","hook_event_name":"PreToolUse","tool_name":"mcp__visualize__show_widget","tool_input":{"widget_code":"<button onclick=\"sendPrompt('A')\">"}})");
    send(LR"({"session_id":"a","hook_event_name":"Stop","last_assistant_message":"Feito."})");
    CHECK(needy() == 1);
    send(LR"({"session_id":"a","hook_event_name":"UserPromptSubmit"})");
    const std::vector<RECT> things{ { 100, 0, 200, 0 }, { 230, 0, 300, 0 } };
    CHECK(NearestFree(40, 20, 8, 500, 8, things) == 40);
    CHECK(NearestFree(120, 20, 8, 500, 8, things) == 72 && NearestFree(195, 20, 8, 500, 8, things) == 308);
    CHECK(NearestFree(900, 20, 8, 500, 8, things) == 480 && NearestFree(120, 300, 8, 500, 8, things) == -1);
    CHECK(SessionLink(L"local_9d2c-Aa") == L"claude://code/continue?session=local_9d2c-Aa" && SessionLink(L"local_a&x=1").empty() && SessionLink(L"http://x").empty() && SessionLink(L"").empty());
    send(LR"({"session_id":"a)"); // cut in the middle
    CHECK(g_sessions.empty());
#undef CHECK
    return line;
}

// ----------------------------------------------------------------

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR args, int)
{
    if (!wcscmp(args, L"--hook")) return Hook();
    if (!wcscmp(args, L"--selftest")) return SelfTest();
    if (FindWindowW(HostClass, nullptr)) return 0; // already open
    g_instance = instance;
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    g_exe = path;
    g_ini = g_exe.substr(0, g_exe.find_last_of(L'\\') + 1) + L"claudinho.ini";
    wchar_t mode[32]{};
    GetPrivateProfileStringW(L"claudinho", L"mode", L"taskbar", mode, 32, g_ini.c_str());
    g_cardMode = !wcscmp(mode, L"notification");
    GetPrivateProfileStringW(L"claudinho", L"style", L"auto", mode, 32, g_ini.c_str());
    for (int i = 0; i < StyleCount; i++) if (!wcscmp(mode, StyleKeys[i])) g_style = static_cast<Style>(i);
    GetPrivateProfileStringW(L"claudinho", L"photo", L"", mode, 32, g_ini.c_str());
    if (!wcsncmp(mode, L"photo-", 6) && !wcspbrk(mode, L"\\/")) g_photo = g_exe.substr(0, g_exe.find_last_of(L'\\') + 1) + mode; // only ever its own copy: it gets deleted
    g_place = static_cast<int>(GetPrivateProfileIntW(L"claudinho", L"place", 0, g_ini.c_str()));
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSW host{};
    host.lpfnWndProc = HostProc; host.hInstance = instance; host.lpszClassName = HostClass;
    WNDCLASSW mascot{};
    mascot.lpfnWndProc = MascotProc; mascot.hInstance = instance; mascot.lpszClassName = MascotClass; mascot.hCursor = LoadCursorW(nullptr, IDC_HAND);
    RegisterClassW(&host);
    RegisterClassW(&mascot);
    // A hidden top-level window: a message-only one gets no TaskbarCreated.
    g_host = CreateWindowExW(WS_EX_TOOLWINDOW, HostClass, L"Claudinho", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
    if (!g_host) return 1;
    AddTray();
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    return 0;
}
