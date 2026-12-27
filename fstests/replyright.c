/* Test that proc hands out the port of the process that was asked for, and
   nobody else's, when that process ends meanwhile.

   Copyright (C) 2026 Free Software Foundation, Inc.

   This file is part of the GNU Hurd.

   The GNU Hurd is free software; you can redistribute it and/or
   modify it under the terms of the GNU General Public License as
   published by the Free Software Foundation; either version 2, or (at
   your option) any later version.

   The GNU Hurd is distributed in the hope that it will be useful, but
   WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with the GNU Hurd.  If not, see <https://www.gnu.org/licenses/>.  */

#include <errno.h>
#include <error.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include <hurd.h>
#include <hurd/process.h>
#include <mach.h>

#define NEW 4

static process_t proc;
static task_t task, other, new[NEW];

/* A new task, and in PID the process that proc makes of it.  */
static task_t
new_task (pid_t *pid)
{
  task_t t;
  error_t err = task_create (mach_task_self (), 0, &t);

  if (err)
    error (2, err, "task_create");
  err = proc_task2pid (proc, t, pid);
  if (err)
    error (2, err, "proc_task2pid");
  return t;
}

/* End T, and give proc time to see that.  */
static void
end_task (task_t t)
{
  task_terminate (t);
  usleep (1000);
}

static pid_t
start (void (*function) (void))
{
  pid_t pid = fork ();

  if (pid < 0)
    error (2, errno, "fork");
  if (pid == 0)
    {
      function ();
      _exit (0);
    }
  return pid;
}

/* End TASK and OTHER, and make new processes.  GNU Mach gives out the name
   first that was freed last.  In proc the name of OTHER's port goes to the
   first new task, and the name of TASK's port to the port of the new
   process.  */
static void *
replace (void *arg)
{
  pid_t pid;

  usleep (1000);
  end_task (task);
  end_task (other);
  for (int i = 0; i < NEW; i++)
    new[i] = new_task (&pid);
  return NULL;
}

/* Ask for the port of TASK while TASK ends and new processes start.  Return
   whether the answer was the port of another process.  */
static int
wrong_port (void)
{
  process_t port;
  pthread_t thread;
  pid_t pid, got, parent;
  int orphan, wrong = 0;
  error_t err;

  other = new_task (&pid);
  task = new_task (&pid);
  err = pthread_create (&thread, NULL, replace, NULL);
  if (err)
    error (2, err, "pthread_create");
  err = proc_task2proc (proc, task, &port);
  pthread_join (thread, NULL);
  if (! err && MACH_PORT_VALID (port))
    {
      wrong = (! proc_getpids (port, &got, &parent, &orphan) && got != pid);
      mach_port_deallocate (mach_task_self (), port);
    }
  for (int i = 0; i < NEW; i++)
    {
      end_task (new[i]);
      mach_port_deallocate (mach_task_self (), new[i]);
    }
  mach_port_deallocate (mach_task_self (), other);
  mach_port_deallocate (mach_task_self (), task);
  return wrong;
}

static void
ask (void)
{
  process_t port;

  while (! proc_task2proc (getproc (), task, &port))
    mach_port_deallocate (mach_task_self (), port);
}

static void
live (void)
{
  sleep (1);
}

/* Kill a process that is asking for the port of TASK, end TASK, and wait for
   a child.  In proc the name of TASK's port goes to the right to answer that
   wait, and proc cannot send its answer to the process that was killed.
   Return whether the wait ended before the child did.  */
static int
lost_wait (void)
{
  pid_t pid, child, asker;
  int lost;

  task = new_task (&pid);
  child = start (live);
  asker = start (ask);
  usleep (20000);
  kill (asker, SIGKILL);
  usleep (1000);
  end_task (task);
  lost = waitpid (child, NULL, 0) != child;
  if (lost)
    waitpid (child, NULL, 0);
  waitpid (asker, NULL, 0);
  mach_port_deallocate (mach_task_self (), task);
  return lost;
}

int
main (int argc, char **argv)
{
  int rounds = argc > 1 ? atoi (argv[1]) : 10;
  int wrong = 0, lost = 0;

  setvbuf (stdout, NULL, _IONBF, 0);
  proc = getproc ();
  for (int r = 0; r < rounds; r++)
    {
      /* No round takes that long, unless an answer never comes.  */
      alarm (60);
      wrong += wrong_port ();
      lost += lost_wait ();
    }

  printf ("%d of %d answers were another process\n", wrong, rounds);
  printf ("%d of %d waits ended too early\n", lost, rounds);
  return wrong || lost;
}
