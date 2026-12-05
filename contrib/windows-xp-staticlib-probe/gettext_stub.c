#include <stddef.h>
#include <stdint.h>

/* Minimal English-only gettext ABI shim for the Windows Rust link probe. */
char *gettext(const char *message)
{
	return (char *)message;
}

char *dgettext(const char *domain, const char *message)
{
	(void)domain;
	return (char *)message;
}

char *dcgettext(const char *domain, const char *message, int category)
{
	(void)domain;
	(void)category;
	return (char *)message;
}

char *ngettext(const char *singular, const char *plural, unsigned long count)
{
	return (char *)(count == 1 ? singular : plural);
}

char *dngettext(const char *domain, const char *singular, const char *plural,
	unsigned long count)
{
	(void)domain;
	return ngettext(singular, plural, count);
}

char *dcngettext(const char *domain, const char *singular, const char *plural,
	unsigned long count, int category)
{
	(void)domain;
	(void)category;
	return ngettext(singular, plural, count);
}

char *bindtextdomain(const char *domain, const char *directory)
{
	(void)domain;
	return (char *)directory;
}

uint16_t *libintl_wbindtextdomain(const char *domain, const uint16_t *directory)
{
	(void)domain;
	return (uint16_t *)directory;
}

char *textdomain(const char *domain)
{
	return (char *)domain;
}

char *bind_textdomain_codeset(const char *domain, const char *codeset)
{
	(void)domain;
	return (char *)codeset;
}

char *setlocale(int category, const char *locale)
{
	(void)category;
	return (char *)locale;
}
