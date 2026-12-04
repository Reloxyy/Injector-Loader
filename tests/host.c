// Target process for the injection harness. Prints its pid and idles until it
// is killed, so nothing else on the machine has to be used as a test subject.

#include <stdio.h>
#include <windows.h>

int main() {
    printf("host pid=%lu\n", GetCurrentProcessId());
    fflush(stdout);

    for (int tick = 0; tick < 30000; ++tick) {
        Sleep(20);
    }
    return 0;
}
