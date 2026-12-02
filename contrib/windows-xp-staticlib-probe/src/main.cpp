#include <cstdint>

extern "C" std::uint32_t windows_xp_staticlib_probe();

int main()
{
	return windows_xp_staticlib_probe() == 0x5052'4553 ? 0 : 1;
}
