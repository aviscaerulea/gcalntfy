/**
 * gcalntfy 単体テスト
 *
 * src/main.cpp を丸ごと取り込み、static 関数を直接呼び出す。
 * 失敗した検査をファイル名と行番号つきで標準出力に表示する。
 *
 * 終了コード：
 *   0  - すべての検査に成功
 *   1  - 失敗した検査がある
 */
#include "../src/main.cpp"

#include <filesystem>
#include <fstream>

static int g_checks = 0;
static int g_fails  = 0;

// 条件の検査
#define CHECK(cond) do { \
    ++g_checks; \
    if (!(cond)) { ++g_fails; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

// 検査ごとに空の状態で始まる作業ディレクトリ
class TempDir {
public:
    // 空のディレクトリの作成
    TempDir()
        : m_path(std::filesystem::temp_directory_path()
            / ("gcalntfy_test_" + std::to_string(GetCurrentProcessId())))
    {
        std::filesystem::remove_all(m_path);
        std::filesystem::create_directories(m_path);
    }
    // ディレクトリの削除
    ~TempDir() { std::filesystem::remove_all(m_path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    // ディレクトリの絶対パス
    std::wstring path() const { return m_path.wstring(); }

    // ファイルの作成
    void write(const char* name, const std::string& body) const {
        std::ofstream(m_path / name, std::ios::binary) << body;
    }

private:
    std::filesystem::path m_path;
};

// 指定した id とタイトルを持つ予定の作成（開始日時は固定）
static CalendarEvent makeEvent(const std::string& id, const std::string& title) {
    CalendarEvent e;
    e.id       = id;
    e.datetime = "2026-01-05T01:00:00.000Z";
    e.content  = title;
    return e;
}

// タイトルと語句の照合の検査
static void testTitleContainsAny() {
    CHECK(titleContainsAny(L"昼休み", { L"昼休み" }));
    CHECK(titleContainsAny(L"【社内】昼休みの当番", { L"昼休み" }));
    CHECK(titleContainsAny(L"作業時間", { L"昼休み", L"作業時間" }));
    CHECK(!titleContainsAny(L"定例会議", { L"昼休み", L"作業時間" }));
    CHECK(!titleContainsAny(L"昼休", { L"昼休み" }));

    CHECK(titleContainsAny(L"Focus Time", { L"focus" }));
    CHECK(titleContainsAny(L"ＦＯＣＵＳ", { L"focus" }));
    CHECK(titleContainsAny(L"ﾗﾝﾁ", { L"ランチ" }));
    CHECK(titleContainsAny(L"ガイド", { L"ｶﾞｲﾄﾞ" }));

    CHECK(!titleContainsAny(L"らんち", { L"ランチ" }));
    CHECK(!titleContainsAny(L"ランチ", { L"らんち" }));

    CHECK(!titleContainsAny(L"昼休み", {}));
}

// 異体字セレクターと絵文字の語句での照合の検査
static void testTitleContainsAnyWithWeightlessPhrase() {
    CHECK(!titleContainsAny(L"定例会議", { L"\uFE0F" }));
    CHECK(titleContainsAny(L"🍱 昼食", { L"🍱" }));
    CHECK(!titleContainsAny(L"定例会議", { L"🍱" }));
}

// 手動の操作と自動抑制の優先順位の検査
static void testIsMuted() {
    const std::vector<std::wstring> titles = { L"昼休み" };
    const auto lunch   = makeEvent("a", "昼休み");
    const auto meeting = makeEvent("b", "定例会議");

    CHECK(isMuted(lunch, {}, titles));
    CHECK(!isMuted(meeting, {}, titles));
    CHECK(!isMuted(lunch, {}, {}));

    CHECK(!isMuted(lunch, { { "a", { "2026-01-05", false } } }, titles));
    CHECK(isMuted(lunch, { { "a", { "2026-01-05", true } } }, titles));
    CHECK(isMuted(meeting, { { "b", { "2026-01-05", true } } }, titles));
    CHECK(isMuted(lunch, { { "b", { "2026-01-05", false } } }, titles));

    CHECK(!isMuted(makeEvent("a", "定例会議"), {}, titles));

    auto remote = makeEvent("c", "定例会議");
    remote.remote = true;
    CHECK(!isMuted(remote, {}, { L"👥" }));
}

// 設定ファイルからの語句の読み込みの検査
static void testLoadSuppressTitles() {
    using Titles = std::vector<std::wstring>;
    {
        TempDir dir;
        CHECK(loadConfig(dir.path()).suppressTitles.empty());
        dir.write("gcalntfy.toml", "notify_minutes = 5\n");
        CHECK(loadConfig(dir.path()).suppressTitles.empty());
        dir.write("gcalntfy.toml", "suppress_titles = []\n");
        CHECK(loadConfig(dir.path()).suppressTitles.empty());
        dir.write("gcalntfy.toml", "suppress_titles = [\"昼休み\", \"作業時間\"]\n");
        CHECK((loadConfig(dir.path()).suppressTitles == Titles{ L"昼休み", L"作業時間" }));
        dir.write("gcalntfy.toml", "suppress_titles = [\"\", \" \\t\", \"　\", 1, \"昼休み\"]\n");
        CHECK((loadConfig(dir.path()).suppressTitles == Titles{ L"昼休み" }));
    }
    {
        TempDir dir;
        dir.write("gcalntfy.toml", "suppress_titles = [\"昼休み\"]\n");
        dir.write("gcalntfy.local.toml", "suppress_titles = [\"作業時間\"]\n");
        CHECK((loadConfig(dir.path()).suppressTitles == Titles{ L"作業時間" }));
        dir.write("gcalntfy.local.toml", "suppress_titles = []\n");
        CHECK(loadConfig(dir.path()).suppressTitles.empty());
        dir.write("gcalntfy.local.toml", "notify_minutes = 5\n");
        CHECK((loadConfig(dir.path()).suppressTitles == Titles{ L"昼休み" }));
    }
}

// 手動の通知抑制の保存と読み込みの検査
static void testManualMutesPersistence() {
    TempDir dir;
    g_manualMutes = {
        { "suppressed", { "9999-12-31", true } },
        { "released",   { "9999-12-31", false } },
        { "past",       { "2000-01-01", true } },
    };
    saveMutedEvents(dir.path());
    g_manualMutes.clear();
    loadMutedEvents(dir.path());
    CHECK(g_manualMutes.size() == 2);
    CHECK(g_manualMutes.at("suppressed").muted);
    CHECK(!g_manualMutes.at("released").muted);

    g_manualMutes.clear();
    dir.write("muted_events.json", R"([{"key":"old","date":"9999-12-31"}])");
    loadMutedEvents(dir.path());
    CHECK(g_manualMutes.size() == 1);
    CHECK(g_manualMutes.at("old").muted);
    g_manualMutes.clear();
}

// 前日までの手動の通知抑制の破棄の検査
static void testDiscardPastManualMutes() {
    g_manualMutes = {
        { "past-suppressed", { "2026-01-04", true } },
        { "past-released",   { "2026-01-04", false } },
        { "today",           { "2026-01-05", true } },
    };
    discardPastManualMutes("2026-01-05");
    CHECK(g_manualMutes.size() == 1);
    CHECK(g_manualMutes.count("today") == 1);
    g_manualMutes.clear();
}

// トークン更新の失敗の分類の検査
static void testIsTransientTokenError() {
    for (DWORD status : { 0, 407, 408, 429, 500, 503, 599 })
        CHECK(isTransientTokenError(status));
    for (DWORD status : { 200, 400, 401, 403, 404 })
        CHECK(!isTransientTokenError(status));
}

// 予定の一覧のページ分割の検査
static void testParseCalendarEventsPaging() {
    const std::string page = R"({"nextPageToken":"next","items":[
        {"id":"a","summary":"定例会議","start":{"dateTime":"2026-01-05T10:00:00+09:00"}},
        {"id":"b","status":"cancelled","start":{"dateTime":"2026-01-05T11:00:00+09:00"}},
        {"id":"c","summary":"昼休み","start":{"dateTime":"2026-01-05T12:00:00+09:00"}}]})";

    const auto all = parseCalendarEvents(page, 250);
    CHECK(all.errorMsg.empty());
    CHECK(all.nextPageToken == "next");
    CHECK(all.itemCount == 3);
    CHECK(all.events.size() == 2);

    const auto limited = parseCalendarEvents(page, 2);
    CHECK(limited.itemCount == 2);
    CHECK(limited.events.size() == 1);

    const auto tokenOnly = parseCalendarEvents(R"({"nextPageToken":"next"})", 250);
    CHECK(tokenOnly.errorMsg.empty());
    CHECK(tokenOnly.nextPageToken == "next");
    CHECK(tokenOnly.itemCount == 0);

    const auto empty = parseCalendarEvents("{}", 250);
    CHECK(empty.errorMsg.empty());
    CHECK(empty.nextPageToken.empty());

    CHECK(!parseCalendarEvents(R"({"error":{"code":500}})", 250).errorMsg.empty());
}

// 全検査の実行
int main() {
    winrt::init_apartment();
    testTitleContainsAny();
    testTitleContainsAnyWithWeightlessPhrase();
    testIsMuted();
    testLoadSuppressTitles();
    testManualMutesPersistence();
    testDiscardPastManualMutes();
    testIsTransientTokenError();
    testParseCalendarEventsPaging();
    printf("checks: %d, failed: %d\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
