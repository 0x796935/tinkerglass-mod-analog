#include <stdint.h>

int64_t __real_tgc_mono_ms(void);
int64_t __wrap_tgc_mono_ms(void) { return __real_tgc_mono_ms() + (INT64_C(1) << 32); }
