// One job starts at a direct child of an agent. Nested agents start separate jobs.
#include <errno.h>
#include <libproc.h>
#include <limits.h>
#include <mach/mach.h>
#include <math.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define GB (1024.0 * 1024 * 1024)
typedef unsigned long long id_t64;
enum exclusion { ELIGIBLE, APP_TREE, UNVERIFIED };
typedef struct {
  pid_t pid, up;
  id_t64 id, job;
  double mem;
  char name[MAXCOMLEN + 1];
  char tty, loose, state, mark;
  enum exclusion excluded;
} proc;

static double job_limit = 10, mac_limit = 70, least = 2;
static long every = 200;
static int dry, quiet;
static FILE *out;
static uid_t me;
static const char *agents = "claude,codex,omp,opencode,gemini,cursor-agent,droid,amp,goose,aider,copilot,vibe";
static const char *marks = "CLAUDECODE,AI_AGENT,CODEX_THREAD_ID,CODEX_CI,GEMINI_CLI";
static proc *now, *before; static int n, m;
extern char **environ;

static double seconds(void) { struct timeval t; gettimeofday(&t, 0); return t.tv_sec + t.tv_usec / 1e6; }
static void say(const char *format, ...) {
  char when[32]; time_t t = time(0); strftime(when, sizeof when, "%F %T", localtime(&t)); fprintf(out, "%s ", when);
  va_list a; va_start(a, format); vfprintf(out, format, a); va_end(a); fputc('\n', out); fflush(out);
}
static int listed(const char *names, const char *name) {
  size_t length = strlen(name);
  while (*names) {
    size_t item = strcspn(names, ",");
    if (item && item == length && !memcmp(names, name, item)) return 1;
    names += item;
    if (*names) names++;
  }
  return 0;
}
static int order(const void *a, const void *b) { return ((proc *)a)->pid - ((proc *)b)->pid; }
static proc *find(proc *list, int count, pid_t pid) { proc key = { .pid = pid }; return count ? bsearch(&key, list, count, sizeof key, order) : 0; }

// KERN_PROCARGS2 contains argc, the executable path, padding, argv, then env.
static int environment_mark(char *buf, size_t len) {
  int argc;
  if (len <= sizeof argc) return 0;
  memcpy(&argc, buf, sizeof argc);
  if (argc <= 0) return 0;
  char *end = buf + len, *p = buf + sizeof argc;
  p = memchr(p, 0, end - p);
  if (!p) return 0;
  while (p < end && !*p) p++;
  while (argc--) {
    p = memchr(p, 0, end - p);
    if (!p) return 0;
    p++;
  }
  while (p < end && *p) {
    char *nul = memchr(p, 0, end - p);
    if (!nul) return 0;
    char *equals = memchr(p, '=', nul - p);
    if (equals) {
      *equals = 0;
      if (listed(marks, p)) return 1;
    }
    p = nul + 1;
  }
  return 0;
}

static int marked(proc *p) {
  if (p->mark) return p->mark == 2;
  static char buf[1 << 20];
  int mib[3] = { CTL_KERN, KERN_PROCARGS2, p->pid };
  size_t len = sizeof buf;
  if (sysctl(mib, 3, buf, &len, 0, 0)) return 0;
  p->mark = environment_mark(buf, len) ? 2 : 1;
  return p->mark == 2;
}
static int agent(proc *p) { return listed(agents, p->name); }
// Apps opened through Launch Services can inherit an agent's environment.
static enum exclusion app_exclusion(proc *p) {
  char path[PROC_PIDPATHINFO_MAXSIZE] = "";
  if (proc_pidpath(p->pid, path, sizeof path) <= 0 || !*path) return UNVERIFIED;
  const char *home = getenv("HOME"), *own = path;
  if (home && !strncmp(path, home, strlen(home))) own = path + strlen(home);
  if (!strncmp(own, "/Applications/", 14) || !strncmp(path, "/System/", 8) ||
      !strncmp(path, "/Library/", 9) || !strncmp(path, "/usr/libexec/", 13)) return APP_TREE;
  return ELIGIBLE;
}

// A terminal prevents a new match by marker. A known job member keeps its
// identity when its parent exits, even if it still has a terminal.
static id_t64 job(proc *p) {
  if (p->state) return p->job;
  p->state = 1;
  if (agent(p) || p->pid == getpid()) return 0;
  proc *up = p->up > 1 ? find(now, n, p->up) : NULL;
  proc *old = find(before, m, p->pid);
  if (old && old->id != p->id) old = NULL;
  if (old && !strcmp(p->name, old->name)) p->mark = old->mark;
  if (up && agent(up)) {
    p->job = p->id;
  } else if (up && job(up) && !(up->loose && p->tty)) {
    p->job = up->job;
    p->loose = up->loose;
  } else if ((up && up->excluded == APP_TREE) || (old && old->excluded == APP_TREE)) {
    // A helper of an excluded app can inherit the same marker and later detach.
    p->excluded = APP_TREE;
  } else if (old && old->job) {
    p->job = old->job;
    p->loose = 1;
  } else if (up && up->excluded == UNVERIFIED) {
    p->excluded = UNVERIFIED;
  } else if (!p->tty) {
    int has_marker = marked(p);
    if (!p->mark) p->excluded = UNVERIFIED;
    else if (has_marker) p->excluded = app_exclusion(p);
    if (has_marker && p->excluded == ELIGIBLE) {
      p->job = p->id;
      p->loose = 1;
    }
  }
  return p->job;
}

static id_t64 identity(pid_t pid, id_t64 sec, id_t64 usec) {
  return ((sec * 1000000 + usec) << 17) | (id_t64)pid;
}

// Keep the last good sample for tracking detached children, never for decisions.
static int scan(void) {
  static struct kinfo_proc *raw;
  static size_t room;
  int mib[3] = { CTL_KERN, KERN_PROC, KERN_PROC_ALL };
  size_t len = 0;
  if (sysctl(mib, 3, NULL, &len, NULL, 0)) return 0;
  len += 100 * sizeof *raw;
  if (!raw || len > room) {
    struct kinfo_proc *buf = realloc(raw, len);
    if (!buf) return 0;
    raw = buf;
    room = len;
  }
  len = room;
  if (sysctl(mib, 3, raw, &len, NULL, 0)) return 0;
  proc *next = realloc(before, (len / sizeof *raw + 1) * sizeof *now);
  if (!next) return 0;
  before = now;
  m = n;
  n = 0;
  now = next;
  for (size_t i = 0; i < len / sizeof *raw; i++) {
    struct extern_proc *k = &raw[i].kp_proc; if (raw[i].kp_eproc.e_ucred.cr_uid != me || k->p_stat == SZOMB || k->p_pid < 2) continue;
    proc *p = &now[n++]; *p = (proc){ .pid = k->p_pid, .up = raw[i].kp_eproc.e_ppid, .tty = raw[i].kp_eproc.e_tdev != NODEV }; strlcpy(p->name, k->p_comm, sizeof p->name);
    p->id = identity(p->pid, k->p_starttime.tv_sec, k->p_starttime.tv_usec);
  }
  qsort(now, n, sizeof *now, order);
  for (int i = 0; i < n; i++) if (job(&now[i])) { struct rusage_info_v4 r; if (!proc_pid_rusage(now[i].pid, RUSAGE_INFO_V4, (rusage_info_t *)&r)) now[i].mem = r.ri_phys_footprint / GB; }
  return 1;
}
// What all programs together need: memory in use, plus compressed or swapped memory at its full size.
static double demand(void) {
  vm_statistics64_data_t v; mach_msg_type_number_t c = HOST_VM_INFO64_COUNT; static mach_port_t host; if (!host) host = mach_host_self();
  if (host_statistics64(host, HOST_VM_INFO64, (host_info64_t)&v, &c)) return 0;
  return ((double)v.internal_page_count + v.wire_count + v.total_uncompressed_pages_in_compressor) * vm_page_size / GB;
}
static double size_of(id_t64 j) { double s = 0; for (int i = 0; i < n; i++) if (now[i].job == j) s += now[i].mem; return s; }
static id_t64 largest(double *size) { id_t64 best = 0; *size = 0; for (int i = 0; i < n; i++) if (now[i].job && now[i].mem > 0) { double s = size_of(now[i].job); if (s > *size) { *size = s; best = now[i].job; } } return best; }

// Keep live logs short. List and dry-run show every member of the sample.
static void describe(id_t64 j, char *text, size_t room) {
  int count = 0;
  proc *top[3] = { 0 };
  for (int i = 0; i < n; i++) {
    if (now[i].job != j) continue;
    count++;
    for (int k = 0; k < 3; k++) {
      if (top[k] && now[i].mem <= top[k]->mem) continue;
      for (int q = 2; q > k; q--) top[q] = top[q - 1];
      top[k] = &now[i];
      break;
    }
  }
  size_t used = snprintf(text, room, "%d processes:", count);
  for (int k = 0; k < 3 && top[k] && used < room; k++)
    used += snprintf(text + used, room - used, " %s %d %.2f GB", top[k]->name, top[k]->pid, top[k]->mem);
  struct proc_vnodepathinfo v;
  if (top[0] && used < room &&
      proc_pidinfo(top[0]->pid, PROC_PIDVNODEPATHINFO, 0, &v, sizeof v) == sizeof v)
    snprintf(text + used, room - used, "; folder %s", v.pvi_cdir.vip_path);
}

static void members(FILE *dest, id_t64 j) {
  for (int i = 0; i < n; i++) {
    proc *p = &now[i];
    if (p->job == j) fprintf(dest, "    %s %d %.2f GB\n", p->name, p->pid, p->mem);
  }
  fflush(dest);
}

static int same_process(const proc *p) {
  struct proc_bsdinfo b;
  if (proc_pidinfo(p->pid, PROC_PIDTBSDINFO, 0, &b, sizeof b) != sizeof b) return 0;
  return b.pbi_uid == me && b.pbi_status != SZOMB &&
         identity(b.pbi_pid, b.pbi_start_tvsec, b.pbi_start_tvusec) == p->id &&
         !strncmp(b.pbi_comm, p->name, sizeof b.pbi_comm - 1);
}

static void stop(id_t64 j, const char *why) {
  if (dry) {
    say("WOULD STOP a job: %s", why);
    members(out, j);
    return;
  }
  char text[1400];
  describe(j, text, sizeof text);
  double t = seconds();
  int sent = 0, remaining = 1;
  for (int round = 0; round < 6 && remaining; round++) {
    int previous = sent;
    for (int i = 0; i < n; i++) {
      proc *p = &now[i];
      if (p->job != j || !same_process(p)) continue;
      if (!kill(p->pid, SIGKILL)) sent++;
      else if (errno != ESRCH) say("Cannot stop pid %d: %s", p->pid, strerror(errno));
    }
    if (sent == previous) break;
    usleep(3000);
    if (!scan()) {
      say("Could not verify the stop: %s. %s", strerror(errno), text);
      return;
    }
    remaining = 0;
    for (int i = 0; i < n; i++) if (now[i].job == j) remaining++;
  }
  if (!sent || remaining) {
    say("Stop incomplete: %d signals sent. %s. %s", sent, why, text);
    return;
  }
  say("STOPPED a job: %s. %s. It took %.0f ms", why, text, (seconds() - t) * 1000);
  if (!quiet) {
    char script[700];
    snprintf(script, sizeof script, "display notification \"%s\" with title \"memguard stopped an agent job\"", why);
    pid_t pid;
    char *args[] = { "/usr/bin/osascript", "-e", script, 0 };
    if (!posix_spawn(&pid, args[0], 0, 0, args, environ)) waitpid(pid, 0, 0);
  }
}

static int number(const char *value, double *result) {
  char *end;
  errno = 0;
  double v = strtod(value, &end);
  if (errno || end == value || *end || !isfinite(v) || v < 0) return 0;
  *result = v;
  return 1;
}

int main(int c, char **a) {
  double end = 0;
  int list = 0;
  const char *log = NULL;
  out = stdout;
  me = getuid();
  for (int i = 1; i < c; i++) {
    const char *opt = a[i];
    if (!strcmp(opt, "--dry-run")) { dry = 1; continue; }
    if (!strcmp(opt, "--list")) { list = dry = 1; continue; }
    if (!strcmp(opt, "--quiet")) { quiet = 1; continue; }
    if (++i == c || !a[i][0] || !strncmp(a[i], "--", 2)) {
      fprintf(stderr, "Expected a value for %s. Nothing started.\n", opt);
      return 2;
    }
    const char *v = a[i];
    if (!strcmp(opt, "--log")) log = v;
    else if (!strcmp(opt, "--agents")) agents = v;
    else if (!strcmp(opt, "--marks")) marks = v;
    else if (!strcmp(opt, "--every")) {
      char *tail;
      errno = 0;
      every = strtol(v, &tail, 10);
      if (errno || *tail || every < 20 || every > UINT_MAX / 1000) {
        fprintf(stderr, "--every needs a whole number from 20 to %u ms.\n", UINT_MAX / 1000);
        return 2;
      }
    } else {
      double value;
      if (!number(v, &value) || (value == 0 && strcmp(opt, "--for"))) {
        fprintf(stderr, "Invalid number for %s. Use a positive, finite value.\n", opt);
        return 2;
      }
      if (!strcmp(opt, "--job")) job_limit = value;
      else if (!strcmp(opt, "--mac")) mac_limit = value;
      else if (!strcmp(opt, "--least")) least = value;
      else if (!strcmp(opt, "--for")) end = seconds() + value;
      else { fprintf(stderr, "Unknown option %s\n", opt); return 2; }
    }
  }
  if (list) {
    if (!scan()) { perror("Cannot list processes"); return 1; }
    printf("all programs together need %.1f GB\n", demand());
    for (int i = 0; i < n; i++) {
      id_t64 j = now[i].job;
      if (!j) continue;
      int first = 1;
      for (int k = 0; k < i; k++) if (now[k].job == j) { first = 0; break; }
      if (first) {
        printf("  job of %.2f GB\n", size_of(j));
        members(stdout, j);
      }
    }
    return 0;
  }
  if (log) {
    umask(077);
    out = fopen(log, "a");
    if (!out) { perror(log); return 1; }
  }
  say("started: job limit %g GB, limit for the whole Mac %g GB, every %ld ms%s",
      job_limit, mac_limit, every, dry ? ", dry run" : "");
  double quiet_until = 0, told = 0;
  int scan_failed = 0;
  while (!end || seconds() < end) {
    if (!scan()) {
      if (!scan_failed) say("Cannot scan processes: %s. Skipping until the next good scan.", strerror(errno));
      scan_failed = 1;
      usleep(every * 1000);
      continue;
    }
    scan_failed = 0;
    double size, all = demand(), t = seconds();
    id_t64 j = largest(&size);
    char why[200];
    if (j && size > job_limit) {
      snprintf(why, sizeof why, "it needs %.2f GB, the limit is %g GB", size, job_limit);
      stop(j, why);
    } else if (all > mac_limit && t > quiet_until) {
      if (j && size >= least) {
        snprintf(why, sizeof why, "all programs together need %.2f GB, the limit is %g GB, and this job is the largest one with %.2f GB", all, mac_limit, size);
        stop(j, why);
        quiet_until = seconds() + 2;
      } else if (t > told + 600) {
        say("all programs together need %.2f GB, the limit is %g GB, but no job of an agent has %g GB", all, mac_limit, least);
        told = t;
      }
    }
    usleep(every * 1000);
  }
  return scan_failed ? 1 : 0;
}
