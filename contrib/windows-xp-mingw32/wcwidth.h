#ifndef NEWSBOAT_WINDOWS_XP_MINGW32_WCWIDTH_H_
#define NEWSBOAT_WINDOWS_XP_MINGW32_WCWIDTH_H_

#include <stddef.h>
#include <wchar.h>

int wcwidth(wchar_t character);
int wcswidth(const wchar_t* characters, size_t length);

#endif // NEWSBOAT_WINDOWS_XP_MINGW32_WCWIDTH_H_
