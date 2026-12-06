#pragma once

#include "sfh/launcher_policy.h"

namespace sfh::launcher {

using ManagerStage = void (*)(void*, const wchar_t*);
using ManagerOperation = bool (*)(const EntryPaths&, EntryRole, ManagerStage, void*, std::wstring&);

int RunManager(const EntryPaths& paths, EntryRole role, ManagerOperation operation);
int ReportLauncherError(int code, const std::wstring& message, const std::wstring& detail, bool show_dialog = true);

}
