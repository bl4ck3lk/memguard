// Run the real classification and stop paths on a synthetic process table.
#include <assert.h>
#include <libproc.h>
#include <signal.h>
#include <sys/sysctl.h>

static int mock_kill(pid_t pid, int sig);
static int mock_info(int pid, int flavor, uint64_t arg, void *data, int size);
static int mock_sysctl(int *name, unsigned count, void *data, size_t *len, void *v, size_t vl);
#define kill mock_kill
#define proc_pidinfo mock_info
#define sysctl mock_sysctl
#define main watcher
#include "../memguard.c"
#undef main

static int reused, denied, fail_scan, signals;
static int mock_kill(pid_t pid, int sig) {
  assert(sig == SIGKILL);
  assert(pid == 900002 || pid == 900003);
  signals++;
  if (denied) { errno = EPERM; return -1; }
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

static int mock_sysctl(int *name, unsigned count, void *data, size_t *len, void *v, size_t vl) {
  (void)count; (void)data; (void)v; (void)vl;
  assert(name[1] == KERN_PROC);
  if (fail_scan) { errno = ENOMEM; return -1; }
  *len = 0;
  return 0;
}

static void check_log(id_t64 j, const char *expected, int calls) {
  signals = 0;
  out = tmpfile();
  assert(out);
  stop(j, "test");
  rewind(out);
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

  proc tree[] = {
    {.pid=900001, .up=1,      .name="codex"},
    {.pid=900002, .up=900001, .name="zsh"},
    {.pid=900003, .up=900002, .name="worker", .mem=11},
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
  check_log(j, "STOPPED", 2);
  free(now);
  free(before);
  puts("Job membership, environment, process identity and stop reporting passed.");
}
