#pragma once

#include <string>

namespace gmhfr {

bool OpenLog(const std::string& path);
void Log(const char* format, ...) __attribute__((format(printf, 1, 2)));
void LogRaw(const std::string& text);
void CloseLog();

} // namespace gmhfr
