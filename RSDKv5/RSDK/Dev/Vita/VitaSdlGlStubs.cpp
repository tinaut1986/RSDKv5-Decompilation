// SDL2 as VitaSDK's package builds it on some machines (the vitasdk/vitasdk 2026.08 image the release workflow uses)
// has its OpenGL ES backend on vitaGL (SDL_vitagles_vgl.c), and its video code references these even when no GL window
// is ever made. The port uses SDL for audio, input and events only (the picture is SceGxm, Graphics/Vita/), and does
// not link vitaGL: these weak definitions satisfy the link and are never called. An SDL2 without that backend (the
// owner's PC) does not use them, and a program that links vitaGL gets vitaGL's own.
#if defined(__vita__)
extern "C" {
__attribute__((weak)) int vglInitExtended(int, int, int, int, int) { return 0; }
__attribute__((weak)) void *vglGetProcAddress(const char *) { return 0; }
__attribute__((weak)) void vglSwapBuffers(unsigned char) {}
__attribute__((weak)) unsigned int eglSwapInterval(void *, int) { return 0; }
__attribute__((weak)) void glClear(unsigned int) {}
__attribute__((weak)) void glClearColor(float, float, float, float) {}
__attribute__((weak)) void glFinish(void) {}
}
#endif
