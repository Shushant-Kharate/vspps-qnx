/* Codelab step 5: a periodic PPS publisher driven by a QNX pulse timer.
 * Build: qcc -Vgcc_ntox86_64 -o pps_pub pps_pub.c
 * Run:   ./pps_pub &        then: cat /pps/vss/Vehicle */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define TICK_CODE (_PULSE_CODE_MINAVAIL + 1)

int main(void)
{
    mkdir("/pps/vss", 0777);                       /* PPS directories are plain directories */
    int fd = open("/pps/vss/Vehicle", O_WRONLY | O_CREAT, 0666);   /* creates the PPS object */
    if (fd == -1) {
        perror("open /pps/vss/Vehicle (is pps running?)");
        return 1;
    }

    /* A private channel that only this process can send to, and a connection to it. */
    int chid = ChannelCreate(_NTO_CHF_PRIVATE);
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);

    /* A POSIX timer whose expiry is delivered as a pulse on that channel: 20 ms period. */
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, TICK_CODE, 0);
    timer_t tid;
    timer_create(CLOCK_MONOTONIC, &ev, &tid);
    struct itimerspec its = { .it_value = { 0, 20000000 }, .it_interval = { 0, 20000000 } };
    timer_settime(tid, 0, &its, NULL);

    double speed = 0.0;
    for (int tick = 0;; tick++) {
        struct _pulse p;
        if (MsgReceivePulse(chid, &p, sizeof(p), NULL) == -1) {     /* blocks until the next tick */
            if (errno == EINTR) continue;
            perror("MsgReceivePulse");
            return 1;
        }
        speed = (tick % 500) < 250 ? speed + 0.2 : speed - 0.2;   /* ramp up and down */
        char buf[64];
        int n = snprintf(buf, sizeof(buf), "Speed:n:%.1f\n", speed);  /* PPS line: name:encoding:value */
        if (write(fd, buf, (size_t)n) != n) {
            perror("write");
        }
    }
}
