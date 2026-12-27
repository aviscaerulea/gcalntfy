/**
 * 単体テストと画面テストで共用する検査マクロ
 *
 * 失敗した検査をファイル名と行番号つきで標準出力に表示し、件数を数える。
 */
#pragma once
#include <cstdio>
#include <string>

static int g_checks = 0;
static int g_fails  = 0;

// 条件の検査
#define CHECK(cond) do { \
    ++g_checks; \
    if (!(cond)) { ++g_fails; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

// UTF-8 の文字列が期待値と一致するかの検査（不一致なら両方の値を表示する）
#define CHECK_TEXT(actual, expected) do { \
    ++g_checks; \
    const std::string actualText = (actual); \
    const std::string expectedText = (expected); \
    if (actualText != expectedText) { \
        ++g_fails; \
        printf("FAIL %s:%d  %s\n  actual:   %s\n  expected: %s\n", \
            __FILE__, __LINE__, #actual, actualText.c_str(), expectedText.c_str()); \
    } \
} while (0)
