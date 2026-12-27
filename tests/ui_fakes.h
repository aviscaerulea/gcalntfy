/**
 * 画面テスト用の Windows API の差し替え
 *
 * src/main.cpp より先に取り込むと、gcalntfy が利用者の環境に触れる呼び出しだけが、
 * 本ファイルの偽物へ向く。本番のコードは変更しない。
 *
 * 差し替えるもの：時刻、HTTP 通信、レジストリ、Job とミューテックスの名前、exe の場所、
 * トレイアイコン、Toast、カーソル、タスクバー、オーディオ、ブラウザとエディタの起動、ネットワークの監視
 * 本物を使うもの：ウィンドウ、メニュー、描画、スレッド、ファイル、DPAPI、認証のループバック通信
 *
 * main.cpp が取り込むヘッダーは、差し替えのマクロが宣言を書き換えないよう、先にここで取り込む。
 */
#pragma once

#include <ebur128.h>

#include <winsock2.h>
#include <unknwn.h>
#undef GetObject
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.UI.Notifications.h>

#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <shobjidl_core.h>
#include <propsys.h>
#include <propkey.h>
#include <propvarutil.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <audioclient.h>
#include <bcrypt.h>
#include <dpapi.h>
#include <wtsapi32.h>
#include <netioapi.h>
#include "../src/toml.hpp"

#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace fake {

// 偽のカレンダーが返す予定
struct Event {
    std::string id;
    std::string title;
    std::string start;  // 日本時間の "YYYY-MM-DDTHH:MM:SS"、終日の予定は "YYYY-MM-DD"
    bool        remote = false;
    int         reminderMinutes = 0;  // 0 なら個別の通知なし
};

// 偽のサーバーの状態（g_mutex で保護）
struct Server {
    std::map<std::string, std::vector<Event>> calendars{ { "primary", {} } };
    std::map<std::string, DWORD> calendarStatus;  // 200 以外を返すカレンダー
    size_t       pageSize    = 250;
    bool         online      = true;
    std::string  latestTag   = "v0.0.0";
    std::vector<std::string> unexpected;  // 想定しない通信先
};

inline std::mutex g_mutex;
inline Server     g_server;
inline std::vector<std::string> g_toasts;
inline std::vector<std::string> g_opened;
inline std::wstring g_tooltip;
inline HICON      g_trayIcon = nullptr;
inline int        g_trayAdds = 0;
inline std::atomic<int> g_soundCount{0};
inline std::atomic<bool> g_holdPlayback{false};

inline std::wstring g_appDir;
inline std::wstring g_runId;
inline HKEY         g_registryRoot = nullptr;
inline HANDLE       g_uiReady = CreateEventW(nullptr, TRUE, FALSE, nullptr);

inline std::atomic<long long> g_clockOffsetHns{0};
inline std::atomic<long long> g_tickOffsetMs{0};
inline std::atomic<POINT>     g_cursor{POINT{}};

static constexpr char ACCESS_TOKEN[]  = "fake-access-token";
static constexpr char REFRESH_TOKEN[] = "fake-refresh-token";
static constexpr int  ICON_SIZE = 24;

// UTF-16 から UTF-8 への変換
inline std::string utf8(std::wstring_view w) { return winrt::to_string(w); }

// ==================== 時刻 ====================

// 本物の現在時刻（100 ナノ秒単位）
inline long long realNowHns() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return static_cast<long long>(ft.dwHighDateTime) << 32 | ft.dwLowDateTime;
}

// 偽の現在時刻の設定（日本時間）
inline void setClock(const char* jstIso) {
    SYSTEMTIME st = {};
    sscanf_s(jstIso, "%hu-%hu-%huT%hu:%hu:%hu",
        &st.wYear, &st.wMonth, &st.wDay, &st.wHour, &st.wMinute, &st.wSecond);
    FILETIME ft;
    SystemTimeToFileTime(&st, &ft);
    const long long jst = static_cast<long long>(ft.dwHighDateTime) << 32 | ft.dwLowDateTime;
    g_clockOffsetHns = jst - 9LL * 3600 * 10'000'000 - realNowHns();
}

// 偽の時刻と経過時間を進める
inline void advanceClock(long long seconds) {
    g_clockOffsetHns += seconds * 10'000'000;
    g_tickOffsetMs   += seconds * 1000;
}

// 偽の現在時刻（GetSystemTimeAsFileTime の代わり）
inline void WINAPI SystemTimeAsFileTime(FILETIME* ft) {
    const long long now = realNowHns() + g_clockOffsetHns;
    ft->dwLowDateTime  = static_cast<DWORD>(now);
    ft->dwHighDateTime = static_cast<DWORD>(now >> 32);
}

// 偽の現在時刻（GetSystemTime の代わり）
inline void WINAPI SystemTime(SYSTEMTIME* st) {
    FILETIME ft;
    SystemTimeAsFileTime(&ft);
    FileTimeToSystemTime(&ft, st);
}

// 偽の経過時間
inline ULONGLONG WINAPI TickCount64() { return GetTickCount64() + g_tickOffsetMs; }

// ==================== HTTP 通信 ====================

// 偽の接続またはリクエスト
struct Http {
    std::string host, path, authorization, response;
    DWORD       status = 0;
    size_t      readPos = 0;
};

// ハンドルから偽の接続またはリクエストへの変換
inline Http* asHttp(HINTERNET h) { return static_cast<Http*>(h); }

// 予定 1 件の JSON
inline std::string eventJson(const Event& e) {
    const bool allDay = e.start.size() == 10;
    std::string json = R"({"id":")" + e.id + R"(","summary":")" + e.title
        + R"(","htmlLink":"https://calendar.example/event/)" + e.id + R"(","start":{)"
        + (allDay ? R"("date":")" + e.start : R"("dateTime":")" + e.start + "+09:00") + R"("})";
    if (e.remote) json += R"(,"hangoutLink":"https://meet.google.com/abc-defg-hij")";
    if (e.reminderMinutes > 0)
        json += R"(,"reminders":{"useDefault":false,"overrides":[{"method":"popup","minutes":)"
            + std::to_string(e.reminderMinutes) + "}]}";
    return json + "}";
}

// 予定一覧を返す応答の作成（pageToken は続きの開始位置）
inline void respondEvents(Http& req) {
    const std::string prefix = "/calendar/v3/calendars/";
    std::string id = req.path.substr(prefix.size(), req.path.find("/events") - prefix.size());
    if (auto at = id.find("%40"); at != std::string::npos) id.replace(at, 3, "@");

    if (req.authorization != std::string("Bearer ") + ACCESS_TOKEN) {
        req.status = 401;
        return;
    }
    const auto calendar = g_server.calendars.find(id);
    if (calendar == g_server.calendars.end()) {
        req.status = 404;
        return;
    }
    if (auto s = g_server.calendarStatus.find(id); s != g_server.calendarStatus.end()) {
        req.status   = s->second;
        req.response = "{}";
        return;
    }

    const std::string tokenKey = "&pageToken=";
    const size_t tokenPos = req.path.find(tokenKey);
    const auto&  events   = calendar->second;
    const size_t begin = tokenPos == std::string::npos
        ? 0 : std::stoul(req.path.substr(tokenPos + tokenKey.size()));
    const size_t end = (std::min)(begin + g_server.pageSize, events.size());

    req.status   = 200;
    req.response = R"({"items":[)";
    for (size_t i = begin; i < end; ++i)
        req.response += (i > begin ? "," : "") + eventJson(events[i]);
    req.response += "]";
    if (end < events.size()) req.response += R"(,"nextPageToken":")" + std::to_string(end) + "\"";
    req.response += "}";
}

// 通信先ごとの応答の作成（オフラインなら false）
inline bool respond(Http& req) {
    if (req.host == "www.googleapis.com") WaitForSingleObject(g_uiReady, INFINITE);
    std::lock_guard<std::mutex> lk(g_mutex);
    if (!g_server.online) return false;

    if (req.host == "www.googleapis.com") {
        respondEvents(req);
    }
    else if (req.host == "oauth2.googleapis.com") {
        req.status   = 200;
        req.response = std::string(R"({"expires_in":3600,"access_token":")") + ACCESS_TOKEN
            + R"(","refresh_token":")" + REFRESH_TOKEN + R"("})";
    }
    else if (req.host == "api.github.com") {
        req.status   = 200;
        req.response = R"({"tag_name":")" + g_server.latestTag + R"("})";
    }
    else {
        g_server.unexpected.push_back(req.host + req.path);
        return false;
    }
    return true;
}

// 偽のセッションの作成
inline HINTERNET WINAPI HttpOpen(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD) { return new Http; }

// タイムアウトの設定の無視
inline BOOL WINAPI HttpSetTimeouts(HINTERNET, int, int, int, int) { return TRUE; }

// ホスト名を覚えた偽の接続の作成
inline HINTERNET WINAPI HttpConnect(HINTERNET, LPCWSTR host, INTERNET_PORT, DWORD) {
    return new Http{ .host = utf8(host) };
}

// ホスト名とパスを覚えた偽のリクエストの作成
inline HINTERNET WINAPI HttpOpenRequest(HINTERNET connection, LPCWSTR, LPCWSTR path, LPCWSTR,
    LPCWSTR, LPCWSTR*, DWORD)
{
    return new Http{ .host = asHttp(connection)->host, .path = utf8(path) };
}

// 認証ヘッダーの記録と、応答の作成
inline BOOL WINAPI HttpSendRequest(HINTERNET request, LPCWSTR headers, DWORD, LPVOID, DWORD, DWORD, DWORD_PTR) {
    if (headers) {
        const std::string text = utf8(headers);
        const std::string key  = "Authorization: ";
        if (auto pos = text.find(key); pos != std::string::npos) {
            pos += key.size();
            asHttp(request)->authorization = text.substr(pos, text.find("\r\n", pos) - pos);
        }
    }
    return respond(*asHttp(request));
}

// 応答の受信（作成済みのため常に成功）
inline BOOL WINAPI HttpReceiveResponse(HINTERNET, LPVOID) { return TRUE; }

// ステータスコードの取得
inline BOOL WINAPI HttpQueryHeaders(HINTERNET request, DWORD, LPCWSTR, LPVOID out, LPDWORD, LPDWORD) {
    *static_cast<DWORD*>(out) = asHttp(request)->status;
    return TRUE;
}

// 応答の未読のバイト数
inline BOOL WINAPI HttpQueryDataAvailable(HINTERNET request, LPDWORD available) {
    *available = static_cast<DWORD>(asHttp(request)->response.size() - asHttp(request)->readPos);
    return TRUE;
}

// 応答の続きの読み出し
inline BOOL WINAPI HttpReadData(HINTERNET request, LPVOID buf, DWORD size, LPDWORD read) {
    auto* req = asHttp(request);
    *read = static_cast<DWORD>(req->response.copy(static_cast<char*>(buf), size, req->readPos));
    req->readPos += *read;
    return TRUE;
}

// 偽の接続またはリクエストの破棄
inline BOOL WINAPI HttpCloseHandle(HINTERNET h) {
    delete asHttp(h);
    return TRUE;
}

// ==================== レジストリ ====================

// 専用のハイブファイルを HKEY_CURRENT_USER の代わりにする
inline bool openRegistry() {
    const std::wstring file = g_appDir + L"\\registry.hiv";
    if (RegLoadAppKeyW(file.c_str(), &g_registryRoot, KEY_ALL_ACCESS, 0, 0) != ERROR_SUCCESS) return false;
    HKEY run = nullptr;
    if (RegCreateKeyExW(g_registryRoot, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, nullptr,
            0, KEY_WRITE, nullptr, &run, nullptr) != ERROR_SUCCESS) return false;
    return RegCloseKey(run) == ERROR_SUCCESS;
}

// HKEY_CURRENT_USER から専用のハイブへの読み替え
inline HKEY mapKey(HKEY key) { return key == HKEY_CURRENT_USER ? g_registryRoot : key; }

// 専用のハイブからの値の読み出し
inline LSTATUS WINAPI RegGetValue_(HKEY key, LPCWSTR sub, LPCWSTR name, DWORD flags, LPDWORD type, PVOID data, LPDWORD size) {
    return RegGetValueW(mapKey(key), sub, name, flags, type, data, size);
}

// 専用のハイブへのキーの作成
inline LSTATUS WINAPI RegCreateKeyEx_(HKEY key, LPCWSTR sub, DWORD reserved, LPWSTR cls, DWORD options,
    REGSAM access, const LPSECURITY_ATTRIBUTES security, PHKEY out, LPDWORD disposition)
{
    return RegCreateKeyExW(mapKey(key), sub, reserved, cls, options, access, security, out, disposition);
}

// 専用のハイブのキーを開く
inline LSTATUS WINAPI RegOpenKeyEx_(HKEY key, LPCWSTR sub, DWORD options, REGSAM access, PHKEY out) {
    return RegOpenKeyExW(mapKey(key), sub, options, access, out);
}

// ==================== プロセスの識別 ====================

// テストの実行ごとに別の名前を持つミューテックスの作成
inline HANDLE WINAPI CreateMutex_(LPSECURITY_ATTRIBUTES security, BOOL owner, LPCWSTR name) {
    return CreateMutexW(security, owner, (name + g_runId).c_str());
}

// テストの実行ごとに別の名前を持つ Job の作成
inline HANDLE WINAPI CreateJobObject_(LPSECURITY_ATTRIBUTES security, LPCWSTR name) {
    return CreateJobObjectW(security, (name + g_runId).c_str());
}

// 場面のフォルダーに置いたと見せかける exe のパス
inline DWORD WINAPI ModuleFileName(HMODULE, LPWSTR out, DWORD size) {
    wcscpy_s(out, size, (g_appDir + L"\\gcalntfy.exe").c_str());
    return static_cast<DWORD>(wcslen(out));
}

// ==================== トレイアイコンとタスクバー ====================

// 主モニタの作業領域
inline RECT workArea() {
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(MonitorFromPoint(POINT{}, MONITOR_DEFAULTTOPRIMARY), &mi);
    return mi.rcWork;
}

// 偽のトレイアイコンの矩形（作業領域の右下のすぐ下）
inline RECT trayIconRect() {
    const RECT work = workArea();
    const int  left = work.right - 200;
    const int  top  = work.bottom + 8;
    return { left, top, left + ICON_SIZE, top + ICON_SIZE };
}

// トレイアイコンの登録回数、ツールチップ、画像の記録
inline BOOL WINAPI NotifyIcon(DWORD message, PNOTIFYICONDATAW nid) {
    std::lock_guard<std::mutex> lk(g_mutex);
    if (message == NIM_ADD) ++g_trayAdds;
    if (message == NIM_ADD || message == NIM_MODIFY) {
        if (nid->uFlags & NIF_TIP) g_tooltip = (nid->uFlags & NIF_SHOWTIP) ? nid->szTip : L"";
        if (nid->uFlags & NIF_ICON) {
            if (g_trayIcon) DestroyIcon(g_trayIcon);
            g_trayIcon = CopyIcon(nid->hIcon);
        }
    }
    return TRUE;
}

// 偽のトレイアイコンの矩形の取得
inline HRESULT WINAPI NotifyIconGetRect(const NOTIFYICONIDENTIFIER*, RECT* out) {
    *out = trayIconRect();
    return S_OK;
}

// 作業領域の下端に接する偽のタスクバー
inline UINT_PTR WINAPI AppBarMessage(DWORD, PAPPBARDATA data) {
    const RECT work = workArea();
    data->uEdge = ABE_BOTTOM;
    data->rc    = { work.left, work.bottom, work.right, work.bottom + 40 };
    return TRUE;
}

// 偽のカーソル位置
inline BOOL WINAPI CursorPos(LPPOINT out) {
    *out = g_cursor;
    return TRUE;
}

// マウスの離脱の監視の無視
inline BOOL WINAPI TrackMouseEvent_(LPTRACKMOUSEEVENT) { return TRUE; }

// ==================== オーディオ ====================

// 偽の再生デバイスにある、ほかのアプリのオーディオセッション（g_mutex で保護）
struct AudioSession {
    std::wstring      id;
    bool              muted = false;
    AudioSessionState state = AudioSessionStateActive;
};
inline std::vector<AudioSession> g_audioSessions;
inline std::vector<std::string>  g_muteLog;

// テスト自身のプロセスが鳴らしていると見せかけるオーディオセッション
struct FakeAudioSession : winrt::implements<FakeAudioSession, IAudioSessionControl2, ISimpleAudioVolume> {
    // g_audioSessions の要素への結び付け
    explicit FakeAudioSession(size_t index) : m_index(index) {}

    HRESULT __stdcall GetState(AudioSessionState* out) noexcept override {
        std::lock_guard<std::mutex> lk(g_mutex);
        *out = g_audioSessions[m_index].state;
        return S_OK;
    }
    HRESULT __stdcall GetSessionIdentifier(LPWSTR* out) noexcept override {
        std::lock_guard<std::mutex> lk(g_mutex);
        return SHStrDupW(g_audioSessions[m_index].id.c_str(), out);
    }
    HRESULT __stdcall GetProcessId(DWORD* out) noexcept override {
        *out = GetCurrentProcessId();
        return S_OK;
    }
    HRESULT __stdcall SetMute(BOOL mute, LPCGUID) noexcept override {
        std::lock_guard<std::mutex> lk(g_mutex);
        g_audioSessions[m_index].muted = mute;
        g_muteLog.push_back((mute ? "mute " : "unmute ") + utf8(g_audioSessions[m_index].id));
        return S_OK;
    }
    HRESULT __stdcall GetMute(BOOL* out) noexcept override {
        std::lock_guard<std::mutex> lk(g_mutex);
        *out = g_audioSessions[m_index].muted;
        return S_OK;
    }

    HRESULT __stdcall GetDisplayName(LPWSTR*) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall SetDisplayName(LPCWSTR, LPCGUID) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall GetIconPath(LPWSTR*) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall SetIconPath(LPCWSTR, LPCGUID) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall GetGroupingParam(GUID*) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall SetGroupingParam(LPCGUID, LPCGUID) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall RegisterAudioSessionNotification(IAudioSessionEvents*) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall UnregisterAudioSessionNotification(IAudioSessionEvents*) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall GetSessionInstanceIdentifier(LPWSTR*) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall IsSystemSoundsSession() noexcept override { return S_FALSE; }
    HRESULT __stdcall SetDuckingPreference(BOOL) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall SetMasterVolume(float, LPCGUID) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall GetMasterVolume(float*) noexcept override { return E_NOTIMPL; }

private:
    size_t m_index;
};

// FakeAudio の作成
inline HRESULT makeAudio(REFIID iid, void** out);

// 再生デバイスの列挙、再生デバイス 1 台、そのオーディオセッションの列挙を 1 つで兼ねる偽物
struct FakeAudio : winrt::implements<FakeAudio, IMMDeviceEnumerator, IMMDeviceCollection, IMMDevice,
    IAudioSessionManager2, IAudioSessionEnumerator>
{
    HRESULT __stdcall EnumAudioEndpoints(EDataFlow flow, DWORD, IMMDeviceCollection** out) noexcept override {
        if (flow != eRender) return E_NOTFOUND;
        return makeAudio(__uuidof(IMMDeviceCollection), reinterpret_cast<void**>(out));
    }
    HRESULT __stdcall GetDefaultAudioEndpoint(EDataFlow flow, ERole, IMMDevice** out) noexcept override {
        return flow == eRender ? Item(0, out) : E_NOTFOUND;
    }
    HRESULT __stdcall GetCount(UINT* out) noexcept override {
        *out = 1;
        return S_OK;
    }
    HRESULT __stdcall Item(UINT, IMMDevice** out) noexcept override {
        return makeAudio(__uuidof(IMMDevice), reinterpret_cast<void**>(out));
    }
    HRESULT __stdcall Activate(REFIID iid, DWORD, PROPVARIANT*, void** out) noexcept override {
        if (iid == __uuidof(IAudioSessionManager2)) return makeAudio(iid, out);
        while (g_holdPlayback) Sleep(10);
        return E_NOTIMPL;
    }
    HRESULT __stdcall GetSessionEnumerator(IAudioSessionEnumerator** out) noexcept override {
        return makeAudio(__uuidof(IAudioSessionEnumerator), reinterpret_cast<void**>(out));
    }
    HRESULT __stdcall GetCount(int* out) noexcept override {
        std::lock_guard<std::mutex> lk(g_mutex);
        *out = static_cast<int>(g_audioSessions.size());
        return S_OK;
    }
    HRESULT __stdcall GetSession(int index, IAudioSessionControl** out) noexcept override {
        *out = winrt::make_self<FakeAudioSession>(static_cast<size_t>(index)).as<IAudioSessionControl2>().detach();
        return S_OK;
    }

    HRESULT __stdcall GetDevice(LPCWSTR, IMMDevice**) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall RegisterEndpointNotificationCallback(IMMNotificationClient*) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall UnregisterEndpointNotificationCallback(IMMNotificationClient*) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall OpenPropertyStore(DWORD, IPropertyStore**) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall GetId(LPWSTR*) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall GetState(DWORD*) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall GetAudioSessionControl(LPCGUID, DWORD, IAudioSessionControl**) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall GetSimpleAudioVolume(LPCGUID, DWORD, ISimpleAudioVolume**) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall RegisterSessionNotification(IAudioSessionNotification*) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall UnregisterSessionNotification(IAudioSessionNotification*) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall RegisterDuckNotification(LPCWSTR, IAudioVolumeDuckNotification*) noexcept override { return E_NOTIMPL; }
    HRESULT __stdcall UnregisterDuckNotification(IAudioVolumeDuckNotification*) noexcept override { return E_NOTIMPL; }
};

inline HRESULT makeAudio(REFIID iid, void** out) { return winrt::make_self<FakeAudio>()->QueryInterface(iid, out); }

// ==================== 外部のアプリ、ネットワーク ====================

// 開く代わりに URL かファイルを記録する
inline HINSTANCE WINAPI ShellExecuteWide(HWND, LPCWSTR, LPCWSTR target, LPCWSTR, LPCWSTR, INT) {
    std::lock_guard<std::mutex> lk(g_mutex);
    g_opened.push_back(utf8(target));
    return reinterpret_cast<HINSTANCE>(33);
}

// 開く代わりに URL かファイルを記録する（ANSI 版）
inline HINSTANCE WINAPI ShellExecuteAnsi(HWND, LPCSTR, LPCSTR target, LPCSTR, LPCSTR, INT) {
    std::lock_guard<std::mutex> lk(g_mutex);
    g_opened.push_back(target);
    return reinterpret_cast<HINSTANCE>(33);
}

// 音声デバイスだけを偽物にし、ほかの COM オブジェクトは本物を作る
inline HRESULT WINAPI CreateInstance(REFCLSID clsid, LPUNKNOWN outer, DWORD context, REFIID iid, LPVOID* out) {
    if (clsid == __uuidof(MMDeviceEnumerator)) return makeAudio(iid, out);
    return CoCreateInstance(clsid, outer, context, iid, out);
}

// gcalntfy が CreateThread を直接使うのは、通知音の再生だけ
inline HANDLE WINAPI CreateSoundThread(LPSECURITY_ATTRIBUTES security, SIZE_T stack, LPTHREAD_START_ROUTINE proc,
    LPVOID param, DWORD flags, LPDWORD id)
{
    ++g_soundCount;
    return CreateThread(security, stack, proc, param, flags, id);
}

// ネットワークの監視の無視
inline NETIO_STATUS WINAPI NotifyInterfaceChange(ADDRESS_FAMILY, PIPINTERFACE_CHANGE_CALLBACK, PVOID, BOOLEAN, HANDLE*) {
    return NO_ERROR;
}

} // namespace fake

// ==================== Toast ====================

namespace winrt::Windows::UI::Notifications {

// 表示する代わりに内容を記録する通知の送り先
struct FakeToastNotifier {
    // 本文とボタンの記録
    void Show(const ToastNotification& toast) const {
        const auto doc = toast.Content();
        std::string line;
        for (const auto& node : doc.GetElementsByTagName(L"text"))
            line += (line.empty() ? "" : " | ") + to_string(node.InnerText());
        for (const auto& node : doc.GetElementsByTagName(L"action")) {
            const auto button = node.as<Data::Xml::Dom::XmlElement>();
            line += " [" + to_string(button.GetAttribute(L"content")) + "] "
                + to_string(button.GetAttribute(L"arguments"));
        }
        std::lock_guard<std::mutex> lk(fake::g_mutex);
        fake::g_toasts.push_back(line);
    }
};

// 記録用の送り先を返す通知マネージャー
struct FakeToastNotificationManager {
    // 記録用の送り先の作成
    static FakeToastNotifier CreateToastNotifier(const wchar_t*) { return {}; }
};

} // namespace winrt::Windows::UI::Notifications

#define GetSystemTime            fake::SystemTime
#define GetSystemTimeAsFileTime  fake::SystemTimeAsFileTime
#define GetTickCount64           fake::TickCount64
#define WinHttpOpen              fake::HttpOpen
#define WinHttpSetTimeouts       fake::HttpSetTimeouts
#define WinHttpConnect           fake::HttpConnect
#define WinHttpOpenRequest       fake::HttpOpenRequest
#define WinHttpSendRequest       fake::HttpSendRequest
#define WinHttpReceiveResponse   fake::HttpReceiveResponse
#define WinHttpQueryHeaders      fake::HttpQueryHeaders
#define WinHttpQueryDataAvailable fake::HttpQueryDataAvailable
#define WinHttpReadData          fake::HttpReadData
#define WinHttpCloseHandle       fake::HttpCloseHandle
#define RegGetValueW             fake::RegGetValue_
#define RegCreateKeyExW          fake::RegCreateKeyEx_
#define RegOpenKeyExW            fake::RegOpenKeyEx_
#define CreateMutexW             fake::CreateMutex_
#define CreateJobObjectW         fake::CreateJobObject_
#define GetModuleFileNameW       fake::ModuleFileName
#define Shell_NotifyIconW        fake::NotifyIcon
#define Shell_NotifyIconGetRect  fake::NotifyIconGetRect
#define SHAppBarMessage          fake::AppBarMessage
#define GetCursorPos             fake::CursorPos
#define TrackMouseEvent          fake::TrackMouseEvent_
#define ShellExecuteW            fake::ShellExecuteWide
#define ShellExecuteA            fake::ShellExecuteAnsi
#define CoCreateInstance         fake::CreateInstance
#define CreateThread             fake::CreateSoundThread
#define NotifyIpInterfaceChange  fake::NotifyInterfaceChange
#define ToastNotificationManager FakeToastNotificationManager
