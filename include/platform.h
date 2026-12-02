#ifndef NEWSBOAT_PLATFORM_H_
#define NEWSBOAT_PLATFORM_H_

#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// Keep Windows' generic macros from rewriting C++ enum identifiers.
#ifdef ERROR
#undef ERROR
#endif
#ifdef DEBUG
#undef DEBUG
#endif

namespace newsboat {

inline std::string locale_codeset()
{
	const UINT codepage = ::GetACP();
	if (codepage == 65001) {
		return "UTF-8";
	}
	return "CP" + std::to_string(codepage);
}

} // namespace newsboat
#else
#include <langinfo.h>

namespace newsboat {

inline std::string locale_codeset()
{
	const char* codeset = ::nl_langinfo(CODESET);
	return codeset == nullptr ? std::string("UTF-8") : std::string(codeset);
}

} // namespace newsboat
#endif

#endif // NEWSBOAT_PLATFORM_H_
