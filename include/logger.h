#ifndef NEWSBOAT_LOGGER_H_
#define NEWSBOAT_LOGGER_H_

#include <cstdint>
#include <string_view>
#include <utility>

#include "strprintf.h"

// Windows dependencies may define DEBUG as a macro, colliding with the CXX
// bridge's logger::Level::DEBUG enumerator.
#ifdef DEBUG
#undef DEBUG
#endif

#include "libnewsboat-ffi/src/logger.rs.h" // IWYU pragma: export

namespace newsboat {

using Level = logger::Level;

namespace logger {

template<typename... Args>
void log(Level l, std::string_view format, Args&& ... args)
{
	if (l == Level::USERERROR || static_cast<int64_t>(l) <= get_loglevel()) {
		log_internal(l, strprintf::fmt(format, std::forward<Args>(args)...));
	}
}
};

} // namespace newsboat

// see https://kernelnewbies.org/FAQ/DoWhile0
#ifdef NDEBUG
#define LOG(x, ...) \
	do {        \
	} while (0)
#else
#define LOG(x, ...)                                        \
	do {                                               \
		newsboat::logger::log(x, __VA_ARGS__); \
	} while (0)
#endif

#endif /* NEWSBOAT_LOGGER_H_ */
