#pragma once
// CaptionLog.h
// AribCaptionRenderer 向け簡易ログ。
// OutputDebugString と AribCaptionRenderer.log（.ax と同ディレクトリ優先、
// 失敗時は %TEMP%\AribCaptionRenderer.log）の両方へ出力する。

void CaptionLog(const char* format, ...);
void CaptionLogSetEnabled(bool enabled);
