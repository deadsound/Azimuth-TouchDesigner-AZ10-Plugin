// The operator is compiled for the MSVC C++ ABI, which TouchDesigner uses.
// These are the few runtime symbols that ABI expects. The rest of the plugin
// comes from another compiler and shares only the C functions in movie.h.
extern "C" { void *malloc(unsigned long long); void free(void *); void abort(); int _fltused = 0; int _purecall() { abort(); return 0; } }
void *operator new(unsigned long long n) { void *p = malloc(n ? n : 1); if (!p) abort(); return p; }
void operator delete(void *p) noexcept { free(p); }
void operator delete(void *p, unsigned long long) noexcept { free(p); }
