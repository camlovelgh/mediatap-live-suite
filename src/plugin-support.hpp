#pragma once

#include <obs-module.h>
#include <string>

#ifndef PLUGIN_NAME
#define PLUGIN_NAME "mediatap-live-suite"
#endif

#ifndef PLUGIN_VERSION
#define PLUGIN_VERSION "0.1.0"
#endif

#define mt_log(level, format, ...) \
	blog(level, "[%s] " format, PLUGIN_NAME, ##__VA_ARGS__)

#define mt_info(format, ...) mt_log(LOG_INFO, format, ##__VA_ARGS__)
#define mt_warn(format, ...) mt_log(LOG_WARNING, format, ##__VA_ARGS__)
#define mt_error(format, ...) mt_log(LOG_ERROR, format, ##__VA_ARGS__)

namespace mediatap {

/**
 * @brief Returns the full path to a file inside the plugin's data directory.
 */
std::string get_data_file_path(const char *relative_path);

/**
 * @brief Returns the full path to a file inside the plugin's user config directory.
 */
std::string get_config_file_path(const char *relative_path);

/**
 * @brief Returns localized text or fallback if key is missing/untranslated.
 */
const char *mt_text(const char *key, const char *fallback);

} // namespace mediatap
