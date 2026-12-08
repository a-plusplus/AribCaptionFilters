// Log.cpp
#include <windows.h>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <mutex>
#include <string>
#include "Log.h"

namespace
{
    std::mutex g_logMutex;
    int g_enabledState = -1; // -1=未初期化, 0=OFF, 1=ON
    std::string g_moduleDir;
    std::string g_logPath;

    const std::string& ModuleDir()
    {
        if (g_moduleDir.empty())
        {
            char modulePath[MAX_PATH] = {};
            HMODULE hMod = nullptr;
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCSTR>(&AribLog), &hMod) &&
                hMod != nullptr)
            {
                if (GetModuleFileNameA(hMod, modulePath, MAX_PATH) > 0)
                {
                    char* p = strrchr(modulePath, '\\');
                    if (p != nullptr)
                    {
                        *(p + 1) = '\0';
                        g_moduleDir = modulePath;
                    }
                }
            }
        }
        return g_moduleDir;
    }

    bool DetectDefaultEnabled()
    {
        // 1. 環境変数 ARIB_CAPTION_LOG=1
        char envBuf[16] = {};
        DWORD n = GetEnvironmentVariableA("ARIB_CAPTION_LOG", envBuf, sizeof(envBuf));
        if (n > 0 && n < sizeof(envBuf))
        {
            if (envBuf[0] == '1' || _stricmp(envBuf, "true") == 0 || _stricmp(envBuf, "on") == 0)
            {
                return true;
            }
        }
        // 2. .ax と同ディレクトリのフラグファイル AribCaption.log.enable
        const std::string& dir = ModuleDir();
        if (!dir.empty())
        {
            const std::string flagPath = dir + "AribCaption.log.enable";
            if (GetFileAttributesA(flagPath.c_str()) != INVALID_FILE_ATTRIBUTES)
            {
                return true;
            }
        }
        return false;
    }

    const std::string& LogPath()
    {
        if (g_logPath.empty())
        {
            const std::string& dir = ModuleDir();
            if (!dir.empty())
            {
                g_logPath = dir + "AribTsSplitter.log";
            }

            if (g_logPath.empty())
            {
                char tempPath[MAX_PATH] = {};
                DWORD n = GetTempPathA(MAX_PATH, tempPath);
                if (n > 0 && n < MAX_PATH)
                {
                    g_logPath = std::string(tempPath) + "AribTsSplitter.log";
                }
                else
                {
                    g_logPath = "AribTsSplitter.log";
                }
            }
        }
        return g_logPath;
    }
}

void AribLogSetEnabled(bool enabled)
{
    std::lock_guard<std::mutex> lock(g_logMutex);
    g_enabledState = enabled ? 1 : 0;
}

void AribLog(const char* format, ...)
{
    if (format == nullptr)
    {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        if (g_enabledState < 0)
        {
            g_enabledState = DetectDefaultEnabled() ? 1 : 0;
        }
        if (g_enabledState == 0)
        {
            return;
        }
    }

    char message[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);

    char line[1200];
    snprintf(line, sizeof(line), "[AribTsSplitter][%lu] %s\n",
             static_cast<unsigned long>(GetTickCount()), message);

    std::lock_guard<std::mutex> lock(g_logMutex);

    OutputDebugStringA(line);

    HANDLE hFile = CreateFileA(LogPath().c_str(),
                               FILE_APPEND_DATA,
                               FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr,
                               OPEN_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL,
                               nullptr);
    if (hFile != INVALID_HANDLE_VALUE)
    {
        DWORD written = 0;
        WriteFile(hFile, line, static_cast<DWORD>(strlen(line)), &written, nullptr);
        CloseHandle(hFile);
    }
}
