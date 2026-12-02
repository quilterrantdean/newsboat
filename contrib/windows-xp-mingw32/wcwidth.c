#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <limits.h>
#include <windows.h>
#include <wchar.h>

#include "wcwidth.h"

int wcwidth(wchar_t character)
{
	if (character == L'\0') {
		return 0;
	}
	if (character < 0x20 || (character >= 0x7f && character < 0xa0)) {
		return -1;
	}

	WORD character_type = 0;
	if (GetStringTypeW(CT_CTYPE3, &character, 1, &character_type)) {
		if (character_type & (C3_NONSPACING | C3_DIACRITIC | C3_VOWELMARK)) {
			return 0;
		}
		if (character_type & (C3_FULLWIDTH | C3_IDEOGRAPH | C3_KATAKANA | C3_HIRAGANA)) {
			return 2;
		}
	}

	return 1;
}

int wcswidth(const wchar_t* characters, size_t length)
{
	int width = 0;
	for (size_t i = 0; i < length && characters[i] != L'\0'; ++i) {
		const int character_width = wcwidth(characters[i]);
		if (character_width < 0 || width > INT_MAX - character_width) {
			return -1;
		}
		width += character_width;
	}
	return width;
}
