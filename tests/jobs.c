// Run the real classification and stop paths on a synthetic process table.
#include <assert.h>
#include <libproc.h>
#include <signal.h>
#include <sys/sysctl.h>

static int mock_kill(pid_t pid, int sig);
static int mock_info(int pid, int flavor, uint64_t arg, void *data, int size);
static int mock_path(int pid, void *data, uint32_t size);
static int mock_sysctl(int *name, unsigned count, void *data, size_t *len, void *v, size_t vl);
#define kill mock_kill
#define proc_pidinfo mock_info
#define proc_pidpath mock_path
#define proc_pid_rusage(...) (-1)
#define sysctl mock_sysctl
#define main watcher
#include "../memguard.c"
#undef main

static int reused, denied, fail_scan, signals;
static int fail_environment, fail_path, worker_survives;
static int mock_kill(pid_t pid, int sig) {
  assert(sig == SIGKILL);
  assert(pid == 900002 || pid == 900003);
  signals++;
  if (denied || (worker_survives && pid == 900003)) { errno = EPERM; return -1; }
  return 0;
}

static int mock_info(int pid, int flavor, uint64_t arg, void *data, int size) {
  (void)arg;
  if (flavor != PROC_PIDTBSDINFO) return 0;
  struct proc_bsdinfo *b = data;
  assert(size == sizeof *b);
  *b = (struct proc_bsdinfo){ .pbi_pid = pid, .pbi_uid = me, .pbi_start_tvsec = 1 + reused };
  strlcpy(b->pbi_comm, find(now, n, pid)->name, sizeof b->pbi_comm);
  return size;
}

static int mock_path(int pid, void *data, uint32_t size) {
  if (fail_path) return 0;
  return (int)strlcpy(data, pid == 900010 ? "/Applications/Example.app/Example" : "/opt/tool", size);
}

static int mock_sysctl(int *name, unsigned count, void *data, size_t *len, void *v, size_t vl) {
  (void)count; (void)v; (void)vl;
  if (name[1] == KERN_PROCARGS2) {
    if (fail_environment) { errno = ENOMEM; return -1; }
    char env[] = "\x01\0\0\0/bin/tool\0tool\0AI_AGENT=yes\0\0";
    *len = sizeof env;
    memcpy(data, env, *len);
    return 0;
  }
  assert(name[1] == KERN_PROC);
  if (fail_scan) { errno = ENOMEM; return -1; }
  *len = worker_survives ? sizeof(struct kinfo_proc) : 0;
  if (worker_survives && data) {
    struct kinfo_proc *k = data;
    memset(k, 0, sizeof *k);
    k->kp_proc.p_pid = 900003;
    k->kp_proc.p_starttime.tv_sec = 1;
    strlcpy(k->kp_proc.p_comm, "worker", sizeof k->kp_proc.p_comm);
    k->kp_eproc.e_ucred.cr_uid = me;
    k->kp_eproc.e_ppid = 1;
    k->kp_eproc.e_tdev = 1;
  }
  return 0;
}

static void check_markers(void) {
  proc first = {.pid=900020, .id=20, .up=1};
  proc retry = first;
  fail_environment = 1;
  assert(!job(&first));
  fail_environment = 0;
  before = &first;
  m = 1;
  fail_path = 1;
  assert(!job(&retry));
  fail_path = 0;
  before = &retry;
  proc recovered = {.pid=900020, .id=20, .up=1};
  assert(job(&recovered) == recovered.id);

  proc family[] = {
    {.pid=900010, .id=10, .up=1},
    {.pid=900011, .id=11, .up=900010},
    {.pid=900012, .id=12, .up=900011},
    {.pid=900013, .id=13, .up=900010, .name="codex"},
    {.pid=900014, .id=14, .up=900013}
  };
  now = family;
  n = sizeof family / sizeof *family;
  assert(!job(&now[2]) && !now[1].job && !now[0].job);
  assert(job(&now[4]) == 14);
  before = family;
  m = n;
  now = NULL;
  n = 0;
  proc detached = {.pid=900011, .id=11, .up=1};
  proc replacement = {.pid=900011, .id=21, .up=1};
  assert(!job(&detached));
  assert(job(&replacement) == 21);
  before = NULL;
  m = 0;
}

static void check_log(id_t64 j, const char *expected, int calls) {
  signals = 0;
  out = tmpfile();
  assert(out);
  stop(j, "test");
  assert(fseek(out, 0, SEEK_SET) == 0);
  char log[4096] = {0};
  assert(fread(log, 1, sizeof log - 1, out) > 0);
  assert(strstr(log, expected) && signals == calls);
  if (strcmp(expected, "STOPPED")) assert(!strstr(log, "STOPPED"));
  if (dry) {
    assert(strstr(log, "zsh 900002") && strstr(log, "worker 900003"));
    assert(!strstr(log, "900004") && !strstr(log, "900005"));
  }
  fclose(out);
}

int main(void) {
  char args[] = "\x03\0\0\0/bin/tool\0\0tool\0\0AI_AGENT=no\0OTHER=a\0\0";
  char env[] = "\x01\0\0\0/bin/tool\0\0tool\0OTHER=a\0AI_AGENT=yes\0\0";
  assert(!environment_mark(args, sizeof args));
  assert(!environment_mark(env, sizeof env - 4));
  assert(environment_mark(env, sizeof env));
  check_markers();

  proc tree[] = {
    {.pid=900001, .up=1,      .name="codex"},
    {.pid=900002, .up=900001, .name="zsh"},
    {.pid=900003, .up=900002, .name="worker", .mem=11, .tty=1},
    {.pid=900004, .up=900002, .name="claude"},
    {.pid=900005, .up=900004, .name="inner", .mem=1},
    {.pid=900006, .up=1,      .name="control", .tty=1, .mem=12}
  };
  n = sizeof tree / sizeof *tree;
  now = malloc(sizeof tree);
  assert(now);
  memcpy(now, tree, sizeof tree);
  for (int i = 0; i < n; i++) now[i].id = identity(now[i].pid, 1, 0);
  for (int i = 0; i < n; i++) job(&now[i]);
  double size;
  id_t64 j = largest(&size);
  assert(size == 11 && j == now[1].id && now[2].job == j);
  assert(!now[0].job && !now[3].job && !now[5].job && now[4].job == now[4].id);
  proc detached = {.pid=900003, .up=1, .id=now[2].id, .job=j};
  before = &detached;
  m = 1;
  proc survivor = {.pid=900003, .up=1, .id=detached.id};
  assert(job(&survivor) == j && survivor.loose);
  before = NULL;
  m = 0;

  char *opts[] = {"memguard", "--quiet", "--for", "0.05", "--every", "20"};
  fail_scan = 1;
  assert(watcher(6, opts) == 1 && !signals);
  dry = 1;
  check_log(j, "WOULD STOP", 0);
  dry = 0;
  reused = 1;
  check_log(j, "Stop incomplete", 0);
  reused = 0;
  denied = 1;
  check_log(j, "Stop incomplete", 2);
  denied = 0;
  check_log(j, "Could not verify", 2);
  fail_scan = 0;
  worker_survives = 1;
  check_log(j, "Stop incomplete", 3);
  assert(n == 1 && now[0].job == j && now[0].tty);
  worker_survives = 0;
  check_log(j, "STOPPED", 1);
  free(now);
  free(before);
  puts("Job membership, environment, process identity and stop reporting passed.");
}
