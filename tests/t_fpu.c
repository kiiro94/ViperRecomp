#include "rt.h"
void rt_init(const char *);
int main(void) {
    rt_init("Viper Racing/Data/race.bin");
    float f;
    W32(0x1000000, 0x1000100);
    f = 3.0f; memcpy(G + 0x1000004, &f, 4);
    f = 2.0f; memcpy(G + 0x1000120, &f, 4);
    f = 0.5f; memcpy(G + 0x1000124, &f, 4);
    esp -= 4; W32(esp, 0x1000000); esp -= 4; W32(esp, 0xdeadbeef);
    u32 e0 = esp; dispatch(0x41e660);
    printf("st0=%Lg (want 6.5) ftop=%d esp_delta=%d (want 8)\n", ST(0), ftop, (int)(esp - e0));
    return !(ST(0) == 6.5L && esp - e0 == 8);
}
