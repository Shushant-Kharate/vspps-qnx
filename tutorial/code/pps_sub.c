/* Codelab step 6/7: subscribe to every object in /pps/vss and enforce one rule.
 * Build: qcc -Vgcc_ntox86_64 -o pps_sub pps_sub.c
 * Run:   ./pps_sub        (with pps_pub running) */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SPEED_MAX 250.0

int main(void)
{
    /* ".all" = every object in the directory; "wait" = read() blocks until something changes;
       "delta" = each read returns only what changed since the last read. */
    int fd = open("/pps/vss/.all?wait,delta", O_RDONLY);
    if (fd == -1) {
        perror("open /pps/vss/.all");
        return 1;
    }
    char buf[4096];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        if (n <= 0) {
            continue;
        }
        buf[n] = '\0';
        const char *obj = "?";
        for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
            if (line[0] == '@') {               /* "@Vehicle" starts an object block */
                obj = line + 1;
                continue;
            }
            char *c1 = strchr(line, ':');
            char *c2 = c1 ? strchr(c1 + 1, ':') : NULL;
            if (!c1 || !c2) {
                continue;                       /* "-attr" deletions etc. */
            }
            *c1 = '\0';
            *c2 = '\0';
            printf("%s.%s = %s (encoding '%s')\n", obj, line, c2 + 1, c1 + 1);
            if (strcmp(obj, "Vehicle") == 0 && strcmp(line, "Speed") == 0 && atof(c2 + 1) > SPEED_MAX) {
                printf("  ALERT: Vehicle.Speed above %.0f km/h\n", SPEED_MAX);
            }
        }
    }
}
