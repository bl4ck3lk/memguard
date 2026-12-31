// fakeagent <command>: behaves like an agent. It starts the command in a shell of its own, waits, and prints how the shell ended.
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>
int main(int n, char **a) {
  if (n < 2) return 2;
  pid_t p = fork(); if (!p) { execl("/bin/zsh", "zsh", "-f", "-c", a[1], (char *)0); _exit(127); }
  int s; waitpid(p, &s, 0);
  if (WIFSIGNALED(s)) printf("  agent: the shell was ended by signal %d\n", WTERMSIG(s)); else printf("  agent: the shell ended with code %d\n", WEXITSTATUS(s));
  return 0;
}
