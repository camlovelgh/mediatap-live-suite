#include "plugin-support.hpp"

#include <util/platform.h>
#include <cstring>

namespace mediatap {

std::string get_data_file_path(const char *relative_path)
{
	char *raw_path = obs_module_file(relative_path);
	if (!raw_path) {
		return {};
	}
	std::string result(raw_path);
	bfree(raw_path);
	return result;
}

std::string get_config_file_path(const char *relative_path)
{
	char *raw_path = obs_module_config_path(relative_path);
	if (!raw_path) {
		return {};
	}
	std::string result(raw_path);
	bfree(raw_path);
	return result;
}

const char *mt_text(const char *key, const char *fallback)
{
	const char *text = obs_module_text(key);
	if (!text || text[0] == '\0' || std::strcmp(text, key) == 0) {
		return fallback;
	}
	return text;
}

} // namespace mediatap
