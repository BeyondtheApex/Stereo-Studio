// A private import with a known result. It is intentionally independent
// of Vulkan, the renderer SDK and the host import library.
extern "C" __declspec(dllexport) int studioCounter(){return STUDIO_COUNTER;}
