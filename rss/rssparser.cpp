#include "rssparser.h"

#include <cctype>
#include <ctime>
#include <libxml/tree.h>

#include "utils.h"

namespace rsspp {

std::string RssParser::w3cdtf_to_rfc822(const std::string& w3cdtf)
{
	if (w3cdtf.empty()) {
		return "";
	}

	std::tm stm{};
	stm.tm_mday = 1;
	const char* ptr = w3cdtf.c_str();
	const auto parse_number = [&ptr](unsigned int min_digits,
		unsigned int max_digits,
		int& result) {
		result = 0;
		unsigned int digits = 0;
		while (digits < max_digits && std::isdigit(
				static_cast<unsigned char>(*ptr))) {
			result = result * 10 + (*ptr - '0');
			++ptr;
			++digits;
		}
		return digits >= min_digits;
	};

	int year;
	if (!parse_number(4, 4, year)) {
		return "";
	}
	stm.tm_year = year - 1900;

	int value;
	if (*ptr == '-' && ptr[1] != '\0') {
		++ptr;
		if (!parse_number(1, 2, value)) {
			return "";
		}
		stm.tm_mon = value - 1;
		if (*ptr == '-' && ptr[1] != '\0') {
			++ptr;
			if (!parse_number(1, 2, stm.tm_mday)) {
				return "";
			}
		}
	}
	if (*ptr == 'T' && ptr[1] != '\0') {
		++ptr;
		if (!parse_number(1, 2, stm.tm_hour)) {
			return "";
		}
		if (*ptr == ':' && ptr[1] != '\0') {
			++ptr;
			if (!parse_number(1, 2, stm.tm_min)) {
				return "";
			}
		}
		if (*ptr == ':' && ptr[1] != '\0') {
			++ptr;
			if (!parse_number(1, 2, stm.tm_sec)) {
				return "";
			}
		}
	}

	int offs = 0;
	if (*ptr == '+' || *ptr == '-') {
		const char sign = *ptr++;
		int hour;
		int min;
		if (parse_number(1, 2, hour) && *ptr == ':') {
			++ptr;
			if (parse_number(1, 2, min)) {
				offs = 60 * 60 * hour + 60 * min;
				if (sign == '+') {
					offs = -offs;
				}
			}
		}
	}

	// tm_isdst will force mktime to consider DST, like localtime(), but
	// then the offset will be zeroed out, since that was manually added
	// https://github.com/akrennmair/newsbeuter/issues/369
	stm.tm_isdst = -1;

	const time_t local_time = std::mktime(&stm);
	if (local_time == -1) {
		return "";
	}

	const time_t gmttime = local_time + offs;
	return newsboat::utils::mt_strf_localtime("%a, %d %b %Y %H:%M:%S +0000",
			gmttime);
}

} // namespace rsspp
