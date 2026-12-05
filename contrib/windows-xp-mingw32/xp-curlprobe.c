/*
 * xp-curlprobe - report what the statically linked libcurl can do, and fetch a
 * URL the same way Newsboat does.
 *
 * This exists because "Unsupported protocol" on Windows XP is ambiguous: it is
 * both the error for a missing TLS backend and the error for a URL whose scheme
 * libcurl does not know.  The probe prints the protocol table and the TLS
 * backend compiled into the very same libcurl.a that newsboat.exe uses, then
 * performs a request with the error buffer enabled, so the exact cause shows up
 * in the output.
 *
 * Build (from the workflow):
 *   i686-w64-mingw32-gcc -O2 -march=prescott -D_WIN32_WINNT=0x0501 \
 *     -DCURL_STATICLIB -I$curl_prefix/include xp-curlprobe.c \
 *     -o xp-curlprobe.exe windows-xp-api-shim.o $curl_prefix/lib/libcurl.a \
 *     -Wl,-Bstatic -lwinpthread -lz -Wl,-Bdynamic \
 *     -lws2_32 -lcrypt32 -lsecur32 -ladvapi32 -luser32
 *
 * Usage:
 *   xp-curlprobe.exe                     show the libcurl capabilities
 *   xp-curlprobe.exe https://host/feed   fetch a URL with verbose output
 */

#include <curl/curl.h>
#include <stdio.h>

static size_t discard_body(char* data, size_t size, size_t count, void* userp)
{
	(void)data;
	(void)userp;
	return size * count;
}

static void print_capabilities(void)
{
	curl_version_info_data* info = curl_version_info(CURLVERSION_NOW);
	const char* const* protocol = NULL;

	printf("libcurl : %s\n", curl_version());
	printf("ssl     : %s\n", info->ssl_version != NULL ? info->ssl_version : "(none)");
	printf("features: 0x%08x\n", (unsigned int)info->features);
	printf("protocols:");

	for (protocol = info->protocols; protocol != NULL && *protocol != NULL; protocol++) {
		printf(" %s", *protocol);
	}
	printf("\n");
}

int main(int argc, char** argv)
{
	CURLcode result = CURLE_OK;

	if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
		printf("curl_global_init failed\n");
		return 2;
	}

	print_capabilities();

	if (argc > 1) {
		CURL* handle = curl_easy_init();
		char error_buffer[CURL_ERROR_SIZE];

		error_buffer[0] = '\0';

		if (handle == NULL) {
			printf("curl_easy_init failed\n");
			curl_global_cleanup();
			return 2;
		}

		printf("\nfetching %s\n", argv[1]);
		curl_easy_setopt(handle, CURLOPT_URL, argv[1]);
		curl_easy_setopt(handle, CURLOPT_ERRORBUFFER, error_buffer);
		curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 1L);
		curl_easy_setopt(handle, CURLOPT_MAXREDIRS, 10L);
		curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
		curl_easy_setopt(handle, CURLOPT_TIMEOUT, 60L);
		curl_easy_setopt(handle, CURLOPT_ACCEPT_ENCODING, "");
		curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, discard_body);
		curl_easy_setopt(handle, CURLOPT_VERBOSE, 1L);

		result = curl_easy_perform(handle);

		printf("\nresult : %d (%s)\n", (int)result, curl_easy_strerror(result));
		if (error_buffer[0] != '\0') {
			printf("detail : %s\n", error_buffer);
		}

		curl_easy_cleanup(handle);
	}

	curl_global_cleanup();
	return (int)result;
}
