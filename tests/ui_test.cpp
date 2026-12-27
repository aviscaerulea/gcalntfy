/**
 * gcalntfy 画面テスト
 *
 * src/main.cpp を丸ごと取り込んで wmain から動かし、トレイの操作、一覧、メニュー、通知を通しで検査する。
 * 利用者の環境に触れる呼び出しは ui_fakes.h の偽物へ向くため、起動中の gcalntfy にも実データにも触れない。
 * ウィンドウは専用のデスクトップに出すため、利用者の画面には現れない。
 *
 * 場面ごとに別のプロセスで動かし、設定、ログ、画像を exe と同じフォルダーの ui\<場面> に残す。
 *
 * 使用方法：gcalntfy_ui_test.exe [場面の名前...]（省略時はすべての場面。プロジェクトルートで実行する）
 *
 * 終了コード：
 *   0  - すべての場面に成功
 *   1  - 失敗した場面がある、または存在しない場面の名前を指定した
 */
#include "ui_fakes.h"
#include "../src/main.cpp"
#include "check.h"

#include <filesystem>
#include <fstream>
#include <functional>
#include <gdiplus.h>
#include <source_location>
#include <span>

#pragma comment(lib, "gdiplus.lib")

namespace fs = std::filesystem;

static constexpr DWORD WAIT_LIMIT_MS     = 10'000;
static constexpr DWORD SCENARIO_LIMIT_MS = 60'000;
static constexpr DWORD SETTLE_MS         = 300;
static constexpr UINT  WM_RUN_ON_UI      = WM_APP + 1;
static constexpr int   EXIT_PASSED       = 100;
static constexpr int   EXIT_FAILED       = 1;
static constexpr int   EXIT_REPLACED     = 0;

static std::thread       g_appThread;
static std::atomic<bool> g_appExited{false};
static std::atomic<int>  g_appExitCode{-1};
static std::atomic<int>  g_refreshCount{0};
static WNDPROC           g_trayWndProc = nullptr;
static std::string       g_scenarioDir;

// ==================== 待機 ====================

// 条件が成り立つまでの待機（上限を超えたら失敗としてプロセスを終える）
static void waitFor(const char* what, const std::function<bool()>& ready,
    std::source_location at = std::source_location::current())
{
    ++g_checks;
    for (DWORD waited = 0; waited < WAIT_LIMIT_MS; waited += 10) {
        if (ready()) return;
        Sleep(10);
    }
    printf("FAIL %s:%u  timeout: %s\n", at.file_name(), at.line(), what);
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), EXIT_FAILED);
}

// 起きないはずのことが起きるかを見届ける待機
static void settle() { Sleep(SETTLE_MS); }

// ==================== アプリの起動と終了 ====================

// 一覧の組み直しの完了を数え、UI スレッドで関数を実行するウィンドウプロシージャ
static LRESULT CALLBACK observedTrayWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_RUN_ON_UI) {
        (*reinterpret_cast<const std::function<void()>*>(wParam))();
        SetEvent(reinterpret_cast<HANDLE>(lParam));
        return 0;
    }
    const LRESULT result = CallWindowProcW(g_trayWndProc, hWnd, msg, wParam, lParam);
    if (msg == WM_LIST_REFRESH) ++g_refreshCount;
    return result;
}

// UI スレッドでの関数の実行（先に届いたメッセージの処理を待つ）
static void onUi(const std::function<void()>& run) {
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    PostMessageW(g_hWnd, WM_RUN_ON_UI, reinterpret_cast<WPARAM>(&run), reinterpret_cast<LPARAM>(done));
    waitFor("UI thread", [&] { return WaitForSingleObject(done, 0) == WAIT_OBJECT_0; });
    CloseHandle(done);
}

// アプリの起動
static void startApp() {
    g_appThread = std::thread([] {
        g_appExitCode = wmain();
        g_appExited   = true;
    });
    waitFor("tray window", [] { return g_hWnd != nullptr; });
    g_trayWndProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(g_hWnd, GWLP_WNDPROC,
        reinterpret_cast<LONG_PTR>(observedTrayWndProc)));
    SetEvent(fake::g_uiReady);
}

// 取得した予定が画面へ反映されるまでの待機
static void waitForRefresh(int count) {
    waitFor("poll result", [&] { return g_refreshCount >= count; });
}

// 認証済みでの起動と、最初の取得が完了するまでの待機
static void startSignedIn() {
    writeRefreshToken(toWide(fake::REFRESH_TOKEN));
    startApp();
    waitForRefresh(1);
}

// アプリが終了するまでの待機と、終了コードの検査
static void expectExit() {
    waitFor("app exit", [] { return g_appExited.load(); });
    g_appThread.join();
    CHECK(g_appExitCode == 0);
}

// 設定ファイル（gcalntfy.local.toml）の作成
static void writeConfig(const std::string& toml) {
    std::ofstream(fs::path(fake::g_appDir) / "gcalntfy.local.toml", std::ios::binary) << toml;
}

// ==================== 記録の取り出し ====================

// 記録した行の結合と消去
static std::string takeLines(std::vector<std::string>& lines) {
    std::lock_guard<std::mutex> lk(fake::g_mutex);
    std::string joined;
    for (const auto& line : lines) joined += (joined.empty() ? "" : "\n") + line;
    lines.clear();
    return joined;
}

// 指定した件数の Toast が出るまで待ち、余分な Toast も含めて取り出す
static std::string takeToasts(size_t count, std::source_location at = std::source_location::current()) {
    waitFor("toast", [&] {
        std::lock_guard<std::mutex> lk(fake::g_mutex);
        return fake::g_toasts.size() >= count;
    }, at);
    settle();
    return takeLines(fake::g_toasts);
}

// 開いた URL かファイルを 1 件待って取り出す
static std::string takeOpened(std::source_location at = std::source_location::current()) {
    waitFor("open", [] {
        std::lock_guard<std::mutex> lk(fake::g_mutex);
        return !fake::g_opened.empty();
    }, at);
    return takeLines(fake::g_opened);
}

// ツールチップの文字列
static std::string tooltip() {
    std::lock_guard<std::mutex> lk(fake::g_mutex);
    return fake::utf8(fake::g_tooltip);
}

// 偽のサーバーが持つ状態の変更
static void editServer(const std::function<void(fake::Server&)>& edit) {
    std::lock_guard<std::mutex> lk(fake::g_mutex);
    edit(fake::g_server);
}

// メインのカレンダーに入れる予定の置き換え
static void setEvents(std::vector<fake::Event> events) {
    editServer([&](fake::Server& s) { s.calendars["primary"] = std::move(events); });
}

// ==================== 画像 ====================

// 撮影した画像
struct Image {
    int width = 0, height = 0;
    std::vector<UINT32> pixels;  // 0x00RRGGBB
};

// 画像の PNG での保存
static void saveImage(Image& image, const char* name) {
    static constexpr CLSID PNG_ENCODER =
        { 0x557CF406, 0x1A04, 0x11D3, { 0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E } };
    Gdiplus::Bitmap bitmap(image.width, image.height, image.width * 4, PixelFormat32bppRGB,
        reinterpret_cast<BYTE*>(image.pixels.data()));
    const auto path = fs::path(fake::g_appDir) / (std::string(name) + ".png");
    CHECK(bitmap.Save(path.c_str(), &PNG_ENCODER) == Gdiplus::Ok);
}

// 指定した大きさのビットマップへの描画と、画素の取り出し
static Image drawImage(int width, int height, const std::function<void(HDC)>& draw) {
    BITMAPINFO bmi = {};
    bmi.bmiHeader = { sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB };
    void*   bits   = nullptr;
    HDC     hdc    = CreateCompatibleDC(nullptr);
    HBITMAP bitmap = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old    = SelectObject(hdc, bitmap);
    draw(hdc);
    GdiFlush();

    Image image{ width, height };
    const auto* first = static_cast<const UINT32*>(bits);
    image.pixels.assign(first, first + static_cast<size_t>(width) * height);
    for (auto& p : image.pixels) p &= 0xFFFFFF;
    SelectObject(hdc, old);
    DeleteObject(bitmap);
    DeleteDC(hdc);
    return image;
}

// ウィンドウの撮影と保存
static Image captureWindow(HWND hWnd, const char* name) {
    RECT rc;
    GetWindowRect(hWnd, &rc);
    Image image = drawImage(rc.right - rc.left, rc.bottom - rc.top,
        [&](HDC hdc) { CHECK(PrintWindow(hWnd, hdc, 0)); });
    saveImage(image, name);
    return image;
}

// トレイアイコンの拡大しての撮影と保存
static Image captureTrayIcon(const char* name) {
    constexpr int SIZE = 128;
    std::lock_guard<std::mutex> lk(fake::g_mutex);
    Image image = drawImage(SIZE, SIZE, [&](HDC hdc) {
        const RECT all = { 0, 0, SIZE, SIZE };
        FillRect(hdc, &all, static_cast<HBRUSH>(GetStockObject(GRAY_BRUSH)));
        DrawIconEx(hdc, 0, 0, fake::g_trayIcon, SIZE, SIZE, 0, nullptr, DI_NORMAL);
    });
    saveImage(image, name);
    return image;
}

// 範囲内で条件を満たす画素の数
static int countPixels(const Image& image, const RECT& rc, const std::function<bool(int, int, int)>& match) {
    int count = 0;
    for (int y = (std::max)(0L, rc.top); y < (std::min)(static_cast<LONG>(image.height), rc.bottom); ++y) {
        for (int x = (std::max)(0L, rc.left); x < (std::min)(static_cast<LONG>(image.width), rc.right); ++x) {
            const UINT32 p = image.pixels[static_cast<size_t>(y) * image.width + x];
            if (match(p >> 16 & 0xFF, p >> 8 & 0xFF, p & 0xFF)) ++count;
        }
    }
    return count;
}

// 画像全体の範囲
static RECT wholeOf(const Image& image) { return { 0, 0, image.width, image.height }; }

// 鮮やかな赤の画素かの判定
static bool isRed(int r, int g, int b) { return r >= 190 && g <= 50 && b <= 50; }

// 濃い画素かの判定（灰色の文字は当てはまらない）
static bool isDark(int r, int g, int b) { return r < 100 && g < 100 && b < 100; }

// 範囲内で、同じ濃い色が横に最も長く続く画素の数
static int longestDarkRun(const Image& image, const RECT& rc) {
    int longest = 0;
    for (LONG y = rc.top; y < rc.bottom; ++y) {
        int run = 0;
        for (LONG x = rc.left; x < rc.right; ++x) {
            const UINT32 p = image.pixels[static_cast<size_t>(y) * image.width + x];
            run     = isDark(p >> 16 & 0xFF, p >> 8 & 0xFF, p & 0xFF) ? run + 1 : 0;
            longest = (std::max)(longest, run);
        }
    }
    return longest;
}

// ==================== トレイと一覧の操作 ====================

// カーソルの移動先をトレイアイコンの中央にする
static void moveCursorToTray() {
    const RECT rc = fake::trayIconRect();
    fake::g_cursor = POINT{ (rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2 };
}

// トレイアイコンの左クリック
static void clickTray() {
    moveCursorToTray();
    SendMessageW(g_hWnd, WM_TRAYICON, 0, MAKELPARAM(NIN_SELECT, 1));
}

// Windows がホバーと判定したときの通知
static void hoverTray() {
    moveCursorToTray();
    SendMessageW(g_hWnd, WM_TRAYICON, 0, MAKELPARAM(NIN_POPUPOPEN, 1));
}

// カーソルのトレイアイコンと一覧からの離脱
static void leaveTray() {
    const RECT work = fake::workArea();
    fake::g_cursor = POINT{ work.left + 1, work.top + 1 };
    SendMessageW(g_hWnd, WM_TRAYICON, 0, MAKELPARAM(NIN_POPUPCLOSE, 1));
}

// 一覧が開くか閉じるまでの待機
static void waitForList(bool visible, std::source_location at = std::source_location::current()) {
    waitFor(visible ? "list open" : "list close", [&] { return isListPopupVisible() == visible; }, at);
}

// 一覧に出ている行の内容（1 行に 1 項目、強調の種類を末尾に添える）
static std::string listText() {
    std::string text;
    onUi([&] {
        for (const auto& row : g_listLayout) {
            if (row.kind == ListRowKind::Separator) continue;
            if (!text.empty()) text += "\n";
            if (row.kind == ListRowKind::Footer) text += wideToUtf8(g_listFooterText);
            if (row.kind == ListRowKind::Empty)  text += wideToUtf8(NO_UPCOMING_EVENTS);
            if (row.kind != ListRowKind::Event) continue;
            const auto& item = g_scheduleItems[row.index];
            text += wideToUtf8(item.label);
            if (item.past)  text += " [past]";
            if (item.soon)  text += " [soon]";
            if (item.next)  text += " [next]";
            if (item.muted) text += " [muted]";
        }
    });
    return text;
}

// 語句を含む行のクライアント矩形
static RECT findRow(const std::wstring& phrase) {
    RECT found = {};
    onUi([&] {
        for (const auto& row : g_listLayout) {
            const std::wstring label = row.kind == ListRowKind::Event ? g_scheduleItems[row.index].label
                : row.kind == ListRowKind::Footer ? g_listFooterText : NO_UPCOMING_EVENTS;
            if (row.kind != ListRowKind::Separator && label.find(phrase) != std::wstring::npos)
                found = listRowRect(g_listWnd, row);
        }
    });
    CHECK(!IsRectEmpty(&found));
    return found;
}

// 語句を含む行の、一覧の画像での範囲
static RECT rowInImage(const std::wstring& phrase) {
    RECT rc = findRow(phrase);
    RECT window;
    GetWindowRect(g_listWnd, &window);
    MapWindowPoints(g_listWnd, nullptr, reinterpret_cast<POINT*>(&rc), 2);
    OffsetRect(&rc, -window.left, -window.top);
    return rc;
}

// 語句を含む行でのマウスボタンの操作
static void clickRow(const std::wstring& phrase, UINT buttonUp) {
    const RECT rc = findRow(phrase);
    const POINT center = { (rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2 };
    POINT screen = center;
    ClientToScreen(g_listWnd, &screen);
    fake::g_cursor = screen;
    SendMessageW(g_listWnd, WM_MOUSEMOVE, 0, MAKELPARAM(center.x, center.y));
    SendMessageW(g_listWnd, buttonUp, 0, MAKELPARAM(center.x, center.y));
}

// カーソルを一覧からトレイアイコンへ戻し、行の強調を消す
static void moveCursorOffRows() {
    moveCursorToTray();
    SendMessageW(g_listWnd, WM_MOUSELEAVE, 0, 0);
}

// ロックの解除の通知（予定の取得と、通知の待ち時間の計算し直しを起こす）
static void unlockSession() { SendMessageW(g_hWnd, WM_WTSSESSION_CHANGE, WTS_SESSION_UNLOCK, 0); }

// ==================== メニューの操作 ====================

// 開いているメニューのウィンドウ（なければ nullptr）
static HWND findMenuWindow() {
    HWND hWnd = nullptr;
    while ((hWnd = FindWindowExW(nullptr, hWnd, L"#32768", nullptr)) != nullptr) {
        DWORD pid = 0;
        GetWindowThreadProcessId(hWnd, &pid);
        if (pid == GetCurrentProcessId() && IsWindowVisible(hWnd)) return hWnd;
    }
    return nullptr;
}

// トレイメニューを開く
static HWND openMenu() {
    moveCursorToTray();
    PostMessageW(g_hWnd, WM_TRAYICON, 0, MAKELPARAM(WM_CONTEXTMENU, 1));
    waitFor("menu open", [] { return findMenuWindow() != nullptr; });
    return findMenuWindow();
}

// メニューを操作するキーの送信
static void pressMenuKey(WPARAM key) { PostMessageW(g_hWnd, WM_KEYDOWN, key, 0); }

// 開いているメニューを選ばずに閉じる
static void closeMenu() {
    pressMenuKey(VK_ESCAPE);
    waitFor("menu close", [] { return findMenuWindow() == nullptr; });
}

// メニューの項目の内容（区切り線は除く）
static std::vector<std::pair<UINT, std::string>> menuItems(HWND menuWindow) {
    std::vector<std::pair<UINT, std::string>> items;
    const auto menu = reinterpret_cast<HMENU>(SendMessageW(menuWindow, MN_GETHMENU, 0, 0));
    for (int i = 0; i < GetMenuItemCount(menu); ++i) {
        wchar_t text[128] = {};
        MENUITEMINFOW info = { sizeof(info) };
        info.fMask      = MIIM_FTYPE | MIIM_ID | MIIM_STATE | MIIM_STRING;
        info.dwTypeData = text;
        info.cch        = _countof(text);
        GetMenuItemInfoW(menu, i, TRUE, &info);
        if (info.fType & MFT_SEPARATOR) continue;
        std::string line = info.fType & MFT_OWNERDRAW ? "(owner draw)" : wideToUtf8(text);
        if (info.fState & MFS_CHECKED)  line += " [on]";
        if (info.fState & MFS_DISABLED) line += " [disabled]";
        items.emplace_back(info.wID, line);
    }
    return items;
}

// トレイメニューを開いて撮影し、項目の内容を返して閉じる
static std::string menuText(const char* imageName) {
    const HWND menu = openMenu();
    settle();
    captureWindow(menu, imageName);
    std::string text;
    for (const auto& [id, line] : menuItems(menu)) text += (text.empty() ? "" : "\n") + line;
    closeMenu();
    return text;
}

// トレイメニューの項目をキーボードで選ぶ
static void chooseMenu(UINT id) {
    const auto items = menuItems(openMenu());
    bool found = false;
    for (const auto& item : items) {
        pressMenuKey(VK_DOWN);
        found = item.first == id;
        if (found) break;
    }
    CHECK(found);
    pressMenuKey(VK_RETURN);
    waitFor("menu close", [] { return findMenuWindow() == nullptr; });
    if (id != IDM_EXIT) onUi([] {});
}

// トレイメニューの「終了」によるアプリの終了
static void exitFromMenu() {
    chooseMenu(IDM_EXIT);
    expectExit();
}

// ==================== 場面の実行 ====================

static int runChild(const std::string& scenario, const std::string& dir, wchar_t* desktop);
static int reportResult(const std::string& scenario);

// 一覧の表示、強調、通知抑制、行のクリック、更新、離脱
static void scenarioList() {
    writeConfig("suppress_titles = [\"昼休み\"]\n");
    setEvents({
        { "morning", "朝会",             "2026-01-05T09:00:00" },
        { "regular", "定例会議",         "2026-01-05T10:30:00", true },
        { "lunch",   "昼休み",           "2026-01-05T12:00:00" },
        { "review",  "設計レビュー",     "2026-01-05T13:00:00" },
        { "meeting", "A&B 打ち合わせ",   "2026-01-05T15:15:00" },
        { "holiday", "創立記念日",       "2026-01-05" },
        { "next",    "翌日の予定",       "2026-01-06T09:00:00" },
    });
    fake::setClock("2026-01-05T10:00:00");
    startSignedIn();

    onUi([] {});
    const Image icon = captureTrayIcon("tray-badge");
    CHECK(countPixels(icon, { 64, 64, 128, 128 }, isRed) > 500);
    CHECK_TEXT(tooltip(), "");

    clickTray();
    waitForList(true);
    CHECK_TEXT(listText(),
        "09:00 朝会 [past]\n"
        "10:30 👥 定例会議（30分後） [soon] [next]\n"
        "12:00 昼休み（2時間後） [muted]\n"
        "13:00 設計レビュー（3時間後）\n"
        "15:15 A&B 打ち合わせ（5時間15分後）\n"
        "本日の以降予定：4 件（右クリックで通知抑制）");
    onUi([] { CHECK(GetActiveWindow() != g_listWnd); });

    const Image list = captureWindow(g_listWnd, "list");
    CHECK(countPixels(list, rowInImage(L"朝会"), isDark) == 0);
    CHECK(countPixels(list, rowInImage(L"定例会議"), isRed) > 20);
    CHECK(countPixels(list, rowInImage(L"設計レビュー"), isRed) == 0);
    CHECK(countPixels(list, rowInImage(L"設計レビュー"), isDark) > 20);
    CHECK(longestDarkRun(list, rowInImage(L"昼休み")) > 80);
    CHECK(longestDarkRun(list, rowInImage(L"設計レビュー")) < 40);

    RECT before;
    GetWindowRect(g_listWnd, &before);
    const RECT work = fake::workArea();
    CHECK(before.bottom == work.bottom);
    CHECK(before.left >= work.left && before.right <= work.right);

    clickRow(L"設計レビュー", WM_RBUTTONUP);
    clickRow(L"昼休み", WM_RBUTTONUP);
    captureWindow(g_listWnd, "list-hot-row");
    moveCursorOffRows();
    const Image muted = captureWindow(g_listWnd, "list-muted");
    CHECK(longestDarkRun(muted, rowInImage(L"設計レビュー")) > 80);
    CHECK(longestDarkRun(muted, rowInImage(L"昼休み")) < 40);

    editServer([](fake::Server& s) {
        s.calendars["primary"].push_back({ "urgent", "臨時の打ち合わせ", "2026-01-05T10:20:00" });
    });
    fake::advanceClock(61);
    unlockSession();
    waitForRefresh(2);
    CHECK(isListPopupVisible());
    CHECK_TEXT(listText(),
        "09:00 朝会 [past]\n"
        "10:20 臨時の打ち合わせ（19分後） [soon] [next]\n"
        "10:30 👥 定例会議（29分後） [soon]\n"
        "12:00 昼休み（1時間59分後）\n"
        "13:00 設計レビュー（2時間59分後） [muted]\n"
        "15:15 A&B 打ち合わせ（5時間14分後）\n"
        "本日の以降予定：5 件（右クリックで通知抑制）");
    RECT after;
    GetWindowRect(g_listWnd, &after);
    CHECK(after.bottom == before.bottom);
    CHECK_TEXT(takeToasts(1), "予定追加 | 1/5 10:20 | 臨時の打ち合わせ [Calendar] https://calendar.example/event/urgent");

    clickRow(L"設計レビュー", WM_LBUTTONUP);
    CHECK_TEXT(takeOpened(), "https://calendar.example/event/review");
    CHECK(!isListPopupVisible());

    chooseMenu(IDM_SHOW_PAST);
    clickTray();
    waitForList(true);
    CHECK(listText().starts_with("10:20 "));
    clickRow(L"本日の以降予定", WM_LBUTTONUP);
    CHECK_TEXT(takeOpened(), wideToUtf8(CALENDAR_TODAY_URL));
    CHECK(!isListPopupVisible());

    clickTray();
    waitForList(true);
    clickTray();
    CHECK(!isListPopupVisible());

    clickTray();
    waitForList(true);
    leaveTray();
    waitForList(false);

    exitFromMenu();
}

// 予定がない日の一覧、エクスプローラーの再起動、ログオフ
static void scenarioEmpty() {
    fake::setClock("2026-01-05T10:00:00");
    startSignedIn();

    onUi([] {});
    CHECK(countPixels(captureTrayIcon("tray-no-badge"), { 64, 64, 128, 128 }, isRed) == 0);
    clickTray();
    waitForList(true);
    CHECK_TEXT(listText(), "本日の以降予定：なし");
    captureWindow(g_listWnd, "list");
    clickRow(L"なし", WM_LBUTTONUP);
    CHECK_TEXT(takeOpened(), wideToUtf8(CALENDAR_TODAY_URL));

    SendMessageW(g_hWnd, WM_TASKBAR_CREATED, 0, 0);
    CHECK(fake::g_trayAdds == 2);

    SendMessageW(g_hWnd, WM_ENDSESSION, TRUE, 0);
    expectExit();
}

// 画面に収まらない件数の一覧と、複数ページに分かれた取得
static void scenarioOverflow() {
    std::vector<fake::Event> events;
    auto addHour = [&](const char* hour, const std::string& title) {
        for (int minute = 0; minute < 60; ++minute) {
            char start[24];
            sprintf_s(start, "2026-01-05T%s:%02d:00", hour, minute);
            events.push_back({ title + std::to_string(minute), title + std::to_string(minute), start });
        }
    };
    addHour("08", "過去");
    addHour("11", "午前");
    addHour("12", "午後");
    addHour("13", "続き");
    setEvents(events);
    editServer([](fake::Server& s) { s.pageSize = 50; });
    fake::setClock("2026-01-05T10:00:00");
    startSignedIn();

    clickTray();
    waitForList(true);
    const std::string text = listText();
    CHECK(text.starts_with("11:00 午前0（1時間後） [next]\n11:01 午前1（"));
    CHECK(text.ends_with("本日の以降予定：180 件（超過分省略）（右クリックで通知抑制）"));
    captureWindow(g_listWnd, "list");
    RECT rc;
    GetWindowRect(g_listWnd, &rc);
    const RECT work = fake::workArea();
    CHECK(rc.top >= work.top && rc.bottom <= work.bottom);

    exitFromMenu();
}

// ホバーでの表示、直後の左クリックの無視、再表示の抑止、OFF への切り替え
static void scenarioHover() {
    writeConfig("hover_click_guard_ms = 5000\n");
    setEvents({ { "regular", "定例会議", "2026-01-05T13:00:00" } });
    fake::setClock("2026-01-05T10:00:00");
    startSignedIn();

    hoverTray();
    waitForList(true);
    clickTray();
    CHECK(isListPopupVisible());
    fake::advanceClock(6);
    clickTray();
    CHECK(!isListPopupVisible());

    hoverTray();
    settle();
    CHECK(!isListPopupVisible());
    leaveTray();
    hoverTray();
    waitForList(true);
    leaveTray();
    waitForList(false);

    chooseMenu(IDM_HOVER_POPUP);
    hoverTray();
    settle();
    CHECK(!isListPopupVisible());

    exitFromMenu();
}

// 基本通知、個別の通知、直前通知、抑制した予定と終日の予定の除外
static void scenarioNotify() {
    writeConfig("suppress_titles = [\"昼休み\"]\n");
    setEvents({
        { "remote",   "朝の定例",     "2026-01-05T10:30:00", true },
        { "local",    "対面の会議",   "2026-01-05T10:30:00" },
        { "lunch",    "昼休み",       "2026-01-05T10:30:00" },
        { "reminder", "来客の対応",   "2026-01-05T11:00:00", false, 20 },
        { "holiday",  "創立記念日",   "2026-01-05" },
    });
    fake::setClock("2026-01-05T10:24:50");
    startSignedIn();
    chooseMenu(IDM_IMMINENT_NOTIFY);
    CHECK_TEXT(takeToasts(0), "");
    CHECK(fake::g_soundCount == 0);

    CHECK_TEXT(takeToasts(2),
        "10:30 | 👥 朝の定例 [Calendar] https://calendar.example/event/remote\n"
        "10:30 | 対面の会議 [Calendar] https://calendar.example/event/local");
    CHECK(fake::g_soundCount == 1);

    fake::setClock("2026-01-05T10:28:58");
    unlockSession();
    CHECK_TEXT(takeToasts(1), "10:30 | 👥 朝の定例 [Calendar] https://calendar.example/event/remote");
    CHECK(fake::g_soundCount == 2);

    chooseMenu(IDM_SOUND_ENABLED);
    fake::setClock("2026-01-05T10:39:58");
    unlockSession();
    CHECK_TEXT(takeToasts(1), "11:00 | 来客の対応 [Calendar] https://calendar.example/event/reminder");
    CHECK(fake::g_soundCount == 2);

    exitFromMenu();
}

// ほかのアプリのオーディオセッションに対するミュートの操作の取り出し
static std::string takeMuteLog() { return takeLines(fake::g_muteLog); }

// 偽のオーディオセッションの置き換え
static void setAudioSessions(std::vector<fake::AudioSession> sessions) {
    std::lock_guard<std::mutex> lk(fake::g_mutex);
    fake::g_audioSessions = std::move(sessions);
}

// 通知音の再生が終わるまでの待機
static void waitForSoundEnd() {
    waitFor("sound end", [] { return g_soundThread && WaitForSingleObject(g_soundThread, 0) == WAIT_OBJECT_0; });
}

// 指定した時刻の通知音を鳴らし、ミュートした状態で再生を止める
static void holdSoundAt(const char* time) {
    fake::g_holdPlayback = true;
    fake::setClock(time);
    unlockSession();
    takeToasts(1);
    waitFor("mute", [] { return !readRegString(REG_MUTED_SESSIONS).empty(); });
    settle();
}

// SND-10：通知音の再生中のミュートと復元、再生中の対象アプリの終了、再生中の強制終了
static void scenarioMute() {
    writeConfig("duck_targets = [\"gcalntfy_ui_test.exe\"]\n");
    setAudioSessions({ { L"music" }, { L"silenced", true } });
    setEvents({
        { "first",  "朝会",     "2026-01-05T10:30:00" },
        { "second", "定例会議", "2026-01-05T11:00:00" },
        { "third",  "進捗確認", "2026-01-05T11:30:00" },
    });
    fake::setClock("2026-01-05T10:24:58");
    startSignedIn();
    takeToasts(1);
    waitForSoundEnd();
    CHECK_TEXT(takeMuteLog(), "mute music\nunmute music");
    CHECK(readRegString(REG_MUTED_SESSIONS).empty());

    holdSoundAt("2026-01-05T10:54:58");
    setAudioSessions({ { L"music", true, AudioSessionStateExpired } });
    fake::g_holdPlayback = false;
    waitForSoundEnd();
    CHECK(readRegString(REG_MUTED_SESSIONS) == L"music\n");
    takeMuteLog();
    setAudioSessions({ { L"music", true } });
    fake::setClock("2026-01-05T11:05:00");
    unlockSession();
    waitFor("restore", [] { return readRegString(REG_MUTED_SESSIONS).empty(); });
    CHECK_TEXT(takeMuteLog(), "unmute music");

    holdSoundAt("2026-01-05T11:24:58");
    CHECK_TEXT(takeMuteLog(), "mute music");
    TerminateProcess(GetCurrentProcess(), reportResult("mute"));
}

// SND-10：強制終了で残ったミュートの、対象のアプリが見つかったときの復元
static void scenarioMuteRestore() {
    setAudioSessions({ { L"music", true, AudioSessionStateExpired }, { L"silenced", true } });
    fake::setClock("2026-01-05T11:35:00");
    startSignedIn();
    CHECK_TEXT(takeMuteLog(), "");
    CHECK(readRegString(REG_MUTED_SESSIONS) == L"music\n");

    setAudioSessions({ { L"music", true }, { L"silenced", true } });
    fake::advanceClock(120);
    unlockSession();
    waitForRefresh(2);
    CHECK_TEXT(takeMuteLog(), "unmute music");
    CHECK(readRegString(REG_MUTED_SESSIONS).empty());
    exitFromMenu();
}

// 予定の追加、変更、キャンセルの通知と、「今すぐ更新」の成功と失敗
static void scenarioChange() {
    writeConfig("ext_calendar_ids = [\"team@example.com\"]\n");
    setEvents({
        { "cancelled", "中止になる会議",   "2026-01-05T11:00:00" },
        { "moved",     "延期になる会議",   "2026-01-05T13:00:00" },
        { "tomorrow",  "翌日の会議",       "2026-01-06T10:00:00" },
    });
    editServer([](fake::Server& s) {
        s.calendars["team@example.com"] = { { "team", "チームの会議", "2026-01-05T15:00:00" } };
    });
    fake::setClock("2026-01-05T10:00:00");
    startSignedIn();
    CHECK_TEXT(takeToasts(0), "");

    setEvents({
        { "moved",    "延期になる会議",   "2026-01-05T14:00:00" },
        { "added",    "急な会議",         "2026-01-05T16:00:00" },
        { "tomorrow", "翌日の会議",       "2026-01-06T11:00:00" },
    });
    chooseMenu(IDM_POLL_NOW);
    CHECK_TEXT(takeToasts(4),
        "予定変更 | 1/5 13:00 → 1/5 14:00 | 延期になる会議 [Calendar] https://calendar.example/event/moved\n"
        "予定追加 | 1/5 16:00 | 急な会議 [Calendar] https://calendar.example/event/added\n"
        "予定キャンセル | 1/5 11:00 | 中止になる会議 [Calendar] https://calendar.example/event/cancelled\n"
        "更新完了 | 本日の以降予定：3 件");

    setEvents({});
    editServer([](fake::Server& s) { s.calendarStatus["team@example.com"] = 404; });
    chooseMenu(IDM_POLL_NOW);
    CHECK_TEXT(takeToasts(1),
        "更新できませんでした | 一部のカレンダーを取得できなかったため、前回の予定を維持しています");
    editServer([](fake::Server& s) { s.calendarStatus["primary"] = 500; });
    chooseMenu(IDM_POLL_NOW);
    CHECK_TEXT(takeToasts(1), "更新できませんでした | Google Calendar API に接続できません");

    clickTray();
    waitForList(true);
    CHECK_TEXT(listText(),
        "14:00 延期になる会議（4時間後） [next]\n"
        "15:00 チームの会議（5時間後）\n"
        "16:00 急な会議（6時間後）\n"
        "本日の以降予定：3 件（右クリックで通知抑制）");

    exitFromMenu();
}

// トレイメニューの項目、ON と OFF の切り替え、設定とログとウェブページを開く操作
static void scenarioMenu() {
    fake::setClock("2026-01-05T10:00:00");
    startSignedIn();

    const std::string version = wideToUtf8(L"gcalntfy v" APP_VERSION);
    CHECK_TEXT(menuText("menu"), version + "\n"
        "今すぐ更新\n"
        "通知音を鳴らす [on]\n"
        "　　マイク/カメラ使用中は無効にする [on]\n"
        "直前通知を行う\n"
        "　　リモート会議のみ [on] [disabled]\n"
        "スタートアップ登録\n"
        "過去の予定を表示 [on]\n"
        "マウスホバーで一覧を自動表示 [on]\n"
        "設定ファイルを開く\n"
        "ログファイルを開く\n"
        "終了");

    chooseMenu(IDM_SOUND_ENABLED);
    chooseMenu(IDM_IMMINENT_NOTIFY);
    chooseMenu(IDM_IMMINENT_REMOTE_ONLY);
    chooseMenu(IDM_STARTUP);
    CHECK_TEXT(menuText("menu-toggled"), version + "\n"
        "今すぐ更新\n"
        "通知音を鳴らす\n"
        "　　マイク/カメラ使用中は無効にする [on] [disabled]\n"
        "直前通知を行う [on]\n"
        "　　リモート会議のみ\n"
        "スタートアップ登録 [on]\n"
        "過去の予定を表示 [on]\n"
        "マウスホバーで一覧を自動表示 [on]\n"
        "設定ファイルを開く\n"
        "ログファイルを開く\n"
        "終了");

    wchar_t command[MAX_PATH + 2] = {};
    DWORD   size = sizeof(command);
    CHECK(RegGetValueW(HKEY_CURRENT_USER, REG_RUN_KEY_PATH, REG_RUN_VALUE_NAME,
        RRF_RT_REG_SZ, nullptr, command, &size) == ERROR_SUCCESS);
    CHECK_TEXT(wideToUtf8(command), "\"" + wideToUtf8(fake::g_appDir) + "\\gcalntfy.exe\"");
    chooseMenu(IDM_STARTUP);
    CHECK(!isStartupRegistered());

    chooseMenu(IDM_OPEN_CONFIG);
    CHECK_TEXT(takeOpened(), wideToUtf8(fake::g_appDir) + "\\gcalntfy.toml");
    chooseMenu(IDM_OPEN_LOG);
    CHECK_TEXT(takeOpened(), wideToUtf8(fake::g_appDir) + "\\logs\\2026-01-05.log");
    chooseMenu(IDM_OPEN_GITHUB);
    CHECK_TEXT(takeOpened(), wideToUtf8(GITHUB_URL));

    CHECK(fs::exists(fs::path(fake::g_appDir)
        / "appdata/Microsoft/Windows/Start Menu/Programs/gcalntfy.lnk"));
    exitFromMenu();
}

// 新しいバージョンの通知と、メニューのバージョンの行
static void scenarioUpdate() {
    writeConfig("imminent_seconds = 0\n");
    editServer([](fake::Server& s) { s.latestTag = "v99.0.0"; });
    fake::setClock("2026-01-05T10:00:00");
    startSignedIn();
    CHECK_TEXT(takeToasts(1), "新しいバージョンがあります | " + wideToUtf8(L"v" APP_VERSION)
        + " → v99.0.0 | ボタンをクリックしてリリースページを開いてください [リリースページ] "
        + wideToUtf8(GITHUB_RELEASES_URL));

    const HWND menu = openMenu();
    settle();
    const Image image = captureWindow(menu, "menu-update");
    CHECK(countPixels(image, wholeOf(image), isRed) > 10);
    const auto items = menuItems(menu);
    CHECK_TEXT(items.at(0).second, "(owner draw)");
    CHECK_TEXT(items.at(4).second, "直前通知を行う [disabled]");
    CHECK_TEXT(items.at(5).second, "　　リモート会議のみ [on] [disabled]");
    closeMenu();
    chooseMenu(IDM_OPEN_GITHUB);
    CHECK_TEXT(takeOpened(), wideToUtf8(GITHUB_RELEASES_URL));

    exitFromMenu();
}

// 通知済みの新しいバージョンがある状態での起動
static void scenarioUpdateAgain() {
    editServer([](fake::Server& s) { s.latestTag = "v99.0.0"; });
    fake::setClock("2026-01-05T11:00:00");
    startSignedIn();
    waitFor("update check", [] { return g_updateAvailable.load(); });
    CHECK_TEXT(takeToasts(0), "");
    exitFromMenu();
}

// 認証画面からの応答の再現（ブラウザに出る本文を返す）
static std::string answerAuth(const std::string& authUrl, const std::string& query) {
    const std::string portKey = "127.0.0.1%3A";
    const std::string state   = extractQueryValue(authUrl, "state");
    sockaddr_in addr = {};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<u_short>(std::stoi(authUrl.substr(authUrl.find(portKey) + portKey.size()))));

    WSADATA wsa;
    CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK(connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    const std::string request = "GET /?" + query + "&state=" + state + " HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
    send(s, request.c_str(), static_cast<int>(request.size()), 0);
    std::string response;
    char buf[1024];
    for (int n; (n = recv(s, buf, sizeof(buf), 0)) > 0; ) response.append(buf, n);
    closesocket(s);
    WSACleanup();
    return response;
}

// 認証の要求、拒否、成功と、認証後の取得
static void scenarioAuth() {
    setEvents({ { "regular", "定例会議", "2026-01-05T13:00:00" } });
    fake::setClock("2026-01-05T10:00:00");
    startApp();
    CHECK_TEXT(takeToasts(1), "Google 認証が必要です | クリックしてブラウザで認証してください");
    CHECK_TEXT(tooltip(), "Google 認証が必要です（クリックで開始）");
    CHECK(menuText("menu").find("今すぐ更新 [disabled]") != std::string::npos);

    clickTray();
    std::string url = takeOpened();
    CHECK(url.starts_with(wideToUtf8(OAUTH_AUTH_URL)));
    CHECK_TEXT(extractQueryValue(url, "scope"), urlEncode(wideToUtf8(OAUTH_SCOPE)));
    CHECK(!isListPopupVisible());
    CHECK(answerAuth(url, "error=access_denied").find("認証を完了できませんでした") != std::string::npos);
    waitFor("auth end", [] { return !g_authInProgress; });
    CHECK(g_authRequired);

    clickTray();
    url = takeOpened();
    CHECK(answerAuth(url, "code=fake-code").find("認証完了") != std::string::npos);
    waitForRefresh(1);
    onUi([] {});
    CHECK_TEXT(tooltip(), "");
    clickTray();
    waitForList(true);
    CHECK(listText().starts_with("13:00 定例会議（3時間後）"));

    BYTE  saved[1024];
    DWORD size = sizeof(saved);
    CHECK(RegGetValueW(HKEY_CURRENT_USER, REG_KEY_PATH, REG_REFRESH_TOKEN,
        RRF_RT_REG_BINARY, nullptr, saved, &size) == ERROR_SUCCESS);
    CHECK(std::string(saved, saved + size).find(fake::REFRESH_TOKEN) == std::string::npos);
    CHECK_TEXT(wideToUtf8(readRefreshToken()), fake::REFRESH_TOKEN);

    exitFromMenu();
}

// 再起動の前の、通知抑制とメニューの切り替え
static void scenarioRestart() {
    setEvents({
        { "regular", "定例会議",     "2026-01-05T13:00:00" },
        { "review",  "設計レビュー", "2026-01-05T15:00:00" },
    });
    fake::setClock("2026-01-05T10:00:00");
    startSignedIn();
    clickTray();
    waitForList(true);
    clickRow(L"定例会議", WM_RBUTTONUP);
    chooseMenu(IDM_HOVER_POPUP);
    exitFromMenu();
}

// 通信できない状態での再起動と、前回の予定、通知抑制、メニューの復元
static void scenarioRestartOffline() {
    editServer([](fake::Server& s) { s.online = false; });
    fake::setClock("2026-01-05T11:00:00");
    startApp();
    CHECK_TEXT(takeToasts(1), "接続エラー | ネットワークに接続できません");
    clickTray();
    waitForList(true);
    CHECK_TEXT(listText(),
        "13:00 定例会議（2時間後） [next] [muted]\n"
        "15:00 設計レビュー（4時間後）\n"
        "本日の以降予定：2 件（右クリックで通知抑制）");
    CHECK(menuText("menu").find("マウスホバーで一覧を自動表示\n") != std::string::npos);
    exitFromMenu();
}

// 日付が変わったときの、手動の通知抑制の解除
static void scenarioMidnight() {
    setEvents({ { "night", "夜間の作業", "2026-01-05T23:59:50" } });
    fake::setClock("2026-01-05T23:58:30");
    startSignedIn();
    CHECK_TEXT(takeToasts(1), "23:59 | 夜間の作業 [Calendar] https://calendar.example/event/night");
    clickTray();
    waitForList(true);
    clickRow(L"夜間の作業", WM_RBUTTONUP);
    CHECK(listText().starts_with("23:59 夜間の作業（1分後） [soon] [next] [muted]"));

    setEvents({ { "night", "夜間の作業", "2026-01-06T09:00:00" } });
    fake::advanceClock(120);
    unlockSession();
    waitForRefresh(2);
    CHECK_TEXT(listText(),
        "09:00 夜間の作業（9時間後） [next]\n"
        "本日の以降予定：1 件（右クリックで通知抑制）");
    CHECK_TEXT(takeToasts(0), "");
    exitFromMenu();
}

// 起動し直したときに、先のプロセスがミュートを解除するまで待ってから終了させる動作
static void scenarioReplace() {
    const auto dir = fs::path(fake::g_appDir);
    std::thread old([] { CHECK(runChild("replace-old", g_scenarioDir, nullptr) == EXIT_REPLACED); });
    waitFor("old instance", [&] { return fs::exists(dir / "muted"); });
    CHECK(!fs::exists(dir / "restored"));

    fake::setClock("2026-01-05T10:00:00");
    startSignedIn();
    old.join();
    CHECK(fs::exists(dir / "restored"));
    exitFromMenu();
}

// 新しいプロセスが終了させるまで動き続ける先のプロセス（自分で終わったら失敗）
static void scenarioReplaceOld() {
    const auto dir = fs::path(fake::g_appDir);
    fake::setClock("2026-01-05T09:00:00");
    startSignedIn();
    if (reportResult("replace-old") != EXIT_PASSED) TerminateProcess(GetCurrentProcess(), EXIT_FAILED);
    {
        InstanceGate muting(INFINITE);
        std::ofstream(dir / "muted") << "";
        Sleep(1500);
        std::ofstream(dir / "restored") << "";
    }
    Sleep(WAIT_LIMIT_MS);
    CHECK(!"terminated by the new instance");
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), EXIT_FAILED);
}

// 場面の名前、処理と、同じフォルダーで続けて実行する場面の名前
struct Scenario {
    const char* name;
    void (*run)();
    const char* next = nullptr;
};

static constexpr Scenario SCENARIOS[] = {
    { "list",     scenarioList },
    { "empty",    scenarioEmpty },
    { "overflow", scenarioOverflow },
    { "hover",    scenarioHover },
    { "notify",   scenarioNotify },
    { "mute",     scenarioMute, "mute-restore" },
    { "change",   scenarioChange },
    { "menu",     scenarioMenu },
    { "update",   scenarioUpdate, "update-again" },
    { "auth",     scenarioAuth },
    { "restart",  scenarioRestart, "restart-offline" },
    { "midnight", scenarioMidnight },
    { "replace",  scenarioReplace },
};

static constexpr Scenario CONTINUATIONS[] = {
    { "mute-restore",    scenarioMuteRestore },
    { "update-again",    scenarioUpdateAgain },
    { "restart-offline", scenarioRestartOffline },
    { "replace-old",     scenarioReplaceOld },
};

// 名前が一致する場面（なければ nullptr）
static const Scenario* findScenario(std::span<const Scenario> scenarios, const std::string& name) {
    const auto it = std::ranges::find(scenarios, name, &Scenario::name);
    return it == scenarios.end() ? nullptr : &*it;
}

// テストの exe の絶対パス
static fs::path testExePath() {
    wchar_t path[MAX_PATH] = {};
    DWORD   size = _countof(path);
    CHECK(QueryFullProcessImageNameW(GetCurrentProcess(), 0, path, &size));
    return path;
}

// 場面を実行する子プロセスの起動と終了の待機（戻り値は終了コード）
static int runChild(const std::string& scenario, const std::string& dir, wchar_t* desktop) {
    std::wstring command = L"\"" + testExePath().wstring() + L"\" --child " + toWide(scenario)
        + L" " + toWide(dir) + L" " + fake::g_runId;
    STARTUPINFOW si = { sizeof(si) };
    si.lpDesktop = desktop;
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        printf("FAIL %s  CreateProcessW: %lu\n", scenario.c_str(), GetLastError());
        return EXIT_FAILED;
    }
    DWORD exitCode = EXIT_FAILED;
    if (WaitForSingleObject(pi.hProcess, SCENARIO_LIMIT_MS) == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &exitCode);
    }
    else {
        printf("FAIL %s  timeout\n", scenario.c_str());
        TerminateProcess(pi.hProcess, EXIT_FAILED);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(exitCode);
}

// 専用のデスクトップの名前
static std::wstring testDesktopName() { return L"gcalntfy" + fake::g_runId; }

// 専用のデスクトップで動いているかの判定
static bool onTestDesktop() {
    wchar_t name[MAX_PATH] = {};
    return GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, name, sizeof(name), nullptr)
        && name == testDesktopName();
}

// 想定しない通信の検査と、場面の結果の表示（戻り値は終了コード）
static int reportResult(const std::string& scenario) {
    {
        std::lock_guard<std::mutex> lk(fake::g_mutex);
        for (const auto& url : fake::g_server.unexpected) CHECK_TEXT(url, "");
    }
    printf("%-16s checks: %d, failed: %d\n", scenario.c_str(), g_checks, g_fails);
    fflush(stdout);
    return g_fails ? EXIT_FAILED : EXIT_PASSED;
}

// 子プロセスでの 1 場面の実行
static int childMain(const std::string& scenario) {
    if (!onTestDesktop()) {
        printf("FAIL %s  not on the test desktop\n", scenario.c_str());
        return EXIT_FAILED;
    }
    const fs::path dir(fake::g_appDir);
    const fs::path startMenu = dir / "appdata/Microsoft/Windows/Start Menu/Programs";
    fs::create_directories(startMenu);
    fs::copy_file("gcalntfy.toml", dir / "gcalntfy.toml", fs::copy_options::skip_existing);
    fs::copy_file("src/sound.wav", dir / "sound.wav", fs::copy_options::skip_existing);
    SetEnvironmentVariableW(L"APPDATA", (dir / "appdata").c_str());
    CHECK(fake::openRegistry());

    winrt::init_apartment();
    Gdiplus::GdiplusStartupInput input;
    ULONG_PTR token = 0;
    Gdiplus::GdiplusStartup(&token, &input, nullptr);

    const Scenario* found = findScenario(SCENARIOS, scenario);
    if (!found) found = findScenario(CONTINUATIONS, scenario);
    CHECK(found);
    if (found) found->run();
    return reportResult(scenario);
}

// 1 場面と続きの場面の実行（すべて完走して検査に成功したら true）
static bool runScenario(const Scenario& s, wchar_t* desktop) {
    for (const char* name : { s.name, s.next }) {
        if (!name) continue;
        const int exitCode = runChild(name, s.name, desktop);
        if (exitCode == EXIT_PASSED) continue;
        printf("FAIL %s  exit code: %d\n", name, exitCode);
        return false;
    }
    return true;
}

// 専用のデスクトップで場面を順に実行
int main(int argc, char** argv) {
    const fs::path root = testExePath().parent_path() / "ui";
    if (argc == 5 && std::string(argv[1]) == "--child") {
        g_scenarioDir  = argv[3];
        fake::g_appDir = (root / g_scenarioDir).wstring();
        fake::g_runId  = toWide(argv[4]);
        return childMain(argv[2]);
    }

    for (int i = 1; i < argc; ++i) {
        if (findScenario(SCENARIOS, argv[i])) continue;
        printf("FAIL unknown scenario: %s\n", argv[i]);
        return 1;
    }

    fake::g_runId = L"_uitest_" + std::to_wstring(GetCurrentProcessId());
    std::wstring desktopName = testDesktopName();
    HDESK desktop = CreateDesktopW(desktopName.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    if (!desktop) {
        printf("FAIL CreateDesktopW: %lu\n", GetLastError());
        return 1;
    }

    int ran = 0, failed = 0;
    for (const auto& s : SCENARIOS) {
        const auto selected = [&](const char* arg) { return std::string(arg) == s.name; };
        if (argc > 1 && std::none_of(argv + 1, argv + argc, selected)) continue;
        fs::remove_all(root / s.name);
        ++ran;
        if (!runScenario(s, desktopName.data())) ++failed;
    }
    CloseDesktop(desktop);

    printf("scenarios: %d, failed: %d\n", ran, failed);
    printf("images: %s\n", wideToUtf8(root.wstring()).c_str());
    return failed ? 1 : 0;
}
