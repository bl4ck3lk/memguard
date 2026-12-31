// Test workload. Allocate up to 1 GiB total, with a 20 second alarm per process.
// eat <MB per process> <MB per step> <ms between steps> [children] [detach]
#include <errno.h>
#include <libproc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>
static double now(void) { struct timeval t; gettimeofday(&t, 0); return t.tv_sec + t.tv_usec / 1e6; }
static double footprint(void) { struct rusage_info_v4 r; return proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&r) ? -1 : r.ri_phys_footprint / 1048576.0; }
static void eat(long mb, long step, long wait) {
  double start = now();
  // Reserve the requested size once and fault in only the next step's pages.
  volatile char *p = malloc(mb << 20);
  if (!p) { perror("malloc"); exit(3); }
  for (long got = 0; got < mb;) {
    long take = step < mb - got ? step : mb - got;
    for (long i = got << 20; i < (got + take) << 20; i += 4096) p[i] = (char)rand();
    got += take;
    if (got == mb || got % 100 < take) { printf("  pid %d: %ld MB taken after %.3f s, footprint %.0f MB\n", getpid(), got, now() - start, footprint()); fflush(stdout); }
    if (wait) usleep(wait * 1000);
  }
  usleep(700000);
  free((void *)p);
  printf("  pid %d: finished, nobody stopped it\n", getpid()); fflush(stdout);
}
static long integer(const char *s) {
  errno = 0;
  char *end;
  long value = strtol(s, &end, 10);
  return errno || s == end || *end ? -1 : value;
}
int main(int n, char **a) {
  long mb = n > 1 ? integer(a[1]) : 400, step = n > 2 ? integer(a[2]) : 20;
  long wait_ms = n > 3 ? integer(a[3]) : 50, kids = n > 4 ? integer(a[4]) : 0;
  int detach = n > 5;
  if (n > 6 || (detach && strcmp(a[5], "detach")) || mb <= 0 || step <= 0 ||
      wait_ms < 0 || wait_ms > 20000 || kids < 0 || mb > 1024 / (kids ? kids : 1)) {
    fputs("Invalid arguments or more than 1 GB requested.\n", stderr);
    return 2;
  }
  alarm(20);
  if (!kids) { eat(mb, step, wait_ms); return 0; }
  for (long k = 0; k < kids; k++) if (!fork()) { alarm(20); if (detach) setsid(); usleep(300000); eat(mb, step, wait_ms); _exit(0); }
  if (detach) { printf("  parent %d leaves\n", getpid()); return 0; }
  while (wait(0) > 0) {}
  return 0;
}
