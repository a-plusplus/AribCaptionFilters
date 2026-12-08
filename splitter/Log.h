#pragma once
// Log.h
// 簡易ログ。OutputDebugString とログファイル（%TEMP%\AribTsSource.log）の
// 両方へ出す。実機検証時に「何が起きたか」を後から追うためのものなので、
// 失敗パスでは必ず理由を残すこと。

// printf 形式。可変長引数マクロ経由でも直接呼んでもよい。
void AribLog(const char* format, ...);

// ログを有効/無効にする（既定は有効）。レジストリ等は見ない。
void AribLogSetEnabled(bool enabled);
