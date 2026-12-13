// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

namespace newpipe {

void init_log();
void shutdown_log();
void set_debug_logging(bool enabled);
bool is_debug_logging();
void flush_log();
void log_line(const std::string& message);
void logf(const char* format, ...);
void log_debug(const std::string& message);
void logf_debug(const char* format, ...);

}  // namespace newpipe
