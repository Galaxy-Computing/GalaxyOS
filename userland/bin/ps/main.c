#include <ps.h>
#include <stdio.h>

int main(int argc, char* argv[]) {
    int permillecpu = psCPUUsage(-1);
    printf("cpu usage: %i.%i%%\n", permillecpu / 10, permillecpu % 10);
    return 0;
}