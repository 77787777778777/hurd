/* transrights.c - does a file system give back the rights to its translators

   Copyright (C) 2026 Free Software Foundation, Inc.

   This program is free software; you can redistribute it and/or
   modify it under the terms of the GNU General Public License as
   published by the Free Software Foundation; either version 2, or (at
   your option) any later version.

   This program is distributed in the hope that it will be useful, but
   WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, write to the Free Software
   Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA 02111, USA.  */

/* transrights TRANSLATOR SERVER [ARGUMENT...].  Run as root.

   Put the file system SERVER on a new file of the current directory, and
   TRANSLATOR, /hurd/null for instance, on the root node of SERVER.  Then

     - replace the translator on that root node fifty times.  SERVER takes a
       right to the control port of the old one, to send it away;
     - open the root of SERVER fifty times.  SERVER passes each open on to
       the translator, together with the right to the parent directory, which
       is a new one for each open.

   The task of SERVER must not have more port names afterwards.  Try it with
   one server of libdiskfs and one of libnetfs:

     transrights /hurd/null /hurd/tmpfs 1M
     transrights /hurd/null /hurd/usermux

   Exit status 0 if that is so, 1 if not, 2 if the test cannot be made,
   77 if not root.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <hurd.h>
#include <hurd/fs.h>
#include <hurd/fsys.h>
#include <hurd/process.h>
#include <mach.h>
#include <mach/mach_port.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define TIMES 50

/* Names that may come for other reasons, a thread's for instance.  */
#define MORE 10

/* SERVER is on NODE.  The translators for its root start on the other two in
   turn: a translator is told to go when the file it was started on is
   removed, and the one to be replaced must still be there.  */
#define NODE "transrights.node"
static char *const other[] = { "transrights.other1", "transrights.other2" };

/* Run ARGV and return its exit status, or 128 plus the signal.  */
static int
run (char *const argv[])
{
  pid_t p = fork ();
  int st;

  if (p < 0)
    error (2, errno, "fork");
  if (p == 0)
    {
      execvp (argv[0], argv);
      error (127, errno, "%s", argv[0]);
    }
  if (waitpid (p, &st, 0) != p)
    error (2, errno, "waitpid");
  return WIFSIGNALED (st) ? 128 + WTERMSIG (st) : WEXITSTATUS (st);
}

/* The newest process whose first argument is NAME, and its task.  */
static pid_t
find_server (const char *name, task_t *task)
{
  process_t proc = getproc ();
  pid_t few[256], *pids = few, found = -1;
  mach_msg_type_number_t n = 256, i;
  error_t err = proc_getallpids (proc, &pids, &n);

  if (err)
    error (2, err, "proc_getallpids");
  for (i = 0; i < n; i++)
    {
      char buf[512], *args = buf;
      mach_msg_type_number_t len = sizeof buf;

      if (pids[i] == getpid () || proc_getprocargs (proc, pids[i], &args, &len))
	continue;
      if (len > strlen (name) && strcmp (args, name) == 0 && pids[i] > found)
	found = pids[i];
      if (args != buf)
	vm_deallocate (mach_task_self (), (vm_address_t) args, len);
    }
  if (found >= 0)
    {
      err = proc_pid2task (proc, found, task);
      if (err || ! MACH_PORT_VALID (*task))
	error (2, err, "the task of process %d", (int) found);
    }
  mach_port_deallocate (mach_task_self (), proc);
  return found;
}

/* How many port names TASK has, once they are the same for a second.  */
static unsigned int
count_names (task_t task)
{
  unsigned int last = 0, same = 0, i;

  for (i = 0; i < 80 && same < 4; i++)
    {
      mach_port_name_array_t names;
      mach_port_type_array_t types;
      mach_msg_type_number_t nn = 0, nt = 0;
      error_t err = mach_port_names (task, &names, &nn, &types, &nt);

      if (err)
	error (2, err, "the server has ended");
      vm_deallocate (mach_task_self (), (vm_address_t) names,
		     nn * sizeof *names);
      vm_deallocate (mach_task_self (), (vm_address_t) types,
		     nt * sizeof *types);
      same = nn == last ? same + 1 : 0;
      last = nn;
      usleep (250 * 1000);
    }
  return last;
}

/* Make the file NAME.  */
static void
make_file (const char *name)
{
  int fd = open (name, O_CREAT | O_WRONLY, 0600);

  if (fd < 0)
    error (2, errno, "%s", name);
  close (fd);
}

/* The control port of the active translator on the file NAME.  */
static fsys_t
get_control (const char *name)
{
  file_t node = file_name_lookup (name, O_NOTRANS, 0);
  fsys_t control;
  error_t err;

  if (node == MACH_PORT_NULL)
    error (2, errno, "%s", name);
  err = file_get_translator_cntl (node, &control);
  if (err)
    error (2, err, "the translator on %s", name);
  mach_port_deallocate (mach_task_self (), node);
  return control;
}

/* Put a new TRANSLATOR on the node ROOT, in place of the one there.  It is
   number N.  */
static void
replace (file_t root, char *translator, int n)
{
  char *name = other[n % 2];
  char *put[] = { "settrans", "-ac", name, translator, NULL };
  fsys_t control;
  error_t err;

  unlink (name);
  make_file (name);
  if (run (put))
    error (2, 0, "cannot start %s", translator);

  if (n > 0)
    {
      err = file_get_translator_cntl (root, &control);
      if (err)
	error (2, err, "the translator to be replaced has gone");
      mach_port_deallocate (mach_task_self (), control);
    }

  control = get_control (name);
  err = file_set_translator (root, 0, FS_TRANS_SET, FSYS_GOAWAY_FORCE,
			     "", 0, control, MACH_MSG_TYPE_COPY_SEND);
  if (err)
    error (2, err, "cannot put %s on the root", translator);
  mach_port_deallocate (mach_task_self (), control);
}

int
main (int argc, char **argv)
{
  char *put[argc + 8], *gone[] = { "settrans", "-fga", NODE, NULL };
  unsigned int before = 0, after;
  int bad = 0, i, n = 0, fd;
  uid_t id = 0;
  file_t root, here;
  fsys_t control;
  retry_type retry;
  string_t retry_name;
  task_t task;
  error_t err;

  if (argc < 3)
    error (2, 0, "usage: transrights TRANSLATOR SERVER [ARGUMENT...]");
  if (geteuid ())
    error (77, 0, "must be run as root");
  setvbuf (stdout, NULL, _IOLBF, 0);
  alarm (600);

  make_file (NODE);
  put[n++] = "settrans";
  put[n++] = "-ac";
  put[n++] = NODE;
  for (i = 2; i < argc; i++)
    put[n++] = argv[i];
  put[n] = NULL;
  if (run (put))
    error (2, 0, "cannot start %s", argv[2]);
  if (find_server (argv[2], &task) < 0)
    error (2, 0, "%s does not run", argv[2]);

  /* With a translator on it the root node can only be had this way.  */
  control = get_control (NODE);
  here = getcwdir ();
  err = fsys_getroot (control, here, MACH_MSG_TYPE_COPY_SEND, &id, 1, &id, 1,
		      O_NOTRANS, &retry, retry_name, &root);
  if (err || root == MACH_PORT_NULL)
    error (2, err, "the root node of %s", argv[2]);
  mach_port_deallocate (mach_task_self (), here);
  mach_port_deallocate (mach_task_self (), control);

  /* The first five of each kind make names that stay, those of threads for
     instance.  */
  for (i = 0; i < TIMES + 5; i++)
    {
      if (i == 5)
	before = count_names (task);
      replace (root, argv[1], i);
    }
  after = count_names (task);
  printf ("%s: translator replaced %d times: %u names, then %u\n", argv[2],
	  TIMES, before, after);
  bad += after > before + MORE;

  for (i = 0; i < TIMES + 5; i++)
    {
      if (i == 5)
	before = count_names (task);
      fd = open (NODE, O_RDONLY);
      if (fd < 0)
	error (2, errno, "%s", NODE);
      close (fd);
    }
  after = count_names (task);
  printf ("%s: root opened %d times: %u names, then %u\n", argv[2], TIMES,
	  before, after);
  bad += after > before + MORE;

  mach_port_deallocate (mach_task_self (), root);
  run (gone);
  unlink (NODE);
  unlink (other[0]);
  unlink (other[1]);
  printf ("transrights: %s\n", bad ? "failed" : "ok");
  return bad ? 1 : 0;
}
