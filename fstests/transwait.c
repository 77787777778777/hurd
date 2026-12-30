/* A translator which does not answer holds up only those who ask it
   Copyright (C) 2026 Free Software Foundation, Inc.

   This file is part of the GNU Hurd.

   The GNU Hurd is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 2, or (at your option)
   any later version.

   The GNU Hurd is distributed in the hope that it will be useful, but
   WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with the GNU Hurd; see the file COPYING.  If not, write to the
   Free Software Foundation, 675 Mass Ave, Cambridge, MA 02139, USA.  */

/* transwait DIRECTORY [SECONDS].  This program is the translator of a file
   in DIRECTORY.  A child opens the file, removes it, or gives it another
   translator.  The file system then sends a request to us, and we do not
   answer it for some SECONDS.  Another child must be able to write files
   meanwhile, and to sync them.

   A file system with a journal could not do that, so run it on one: "mke2fs
   -j".  If DIRECTORY is the root of the file system, the file system is also
   asked for its root while that has a translator.

   Run it as the owner of DIRECTORY.  Exit status 1 if somebody else had to
   wait, 2 if the test cannot be made.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <hurd.h>
#include <hurd/fs.h>
#include <mach.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static const char node[] = "transwait.node";
static const char other[] = "transwait.file";
static int seconds = 5;

static struct
{
  volatile int go, files;
} *shared;

/* Make PORT the translator of NAME.  */
static error_t
set_translator (const char *name, mach_port_t port)
{
  error_t err;
  file_t file = file_name_lookup (name, O_NOTRANS, 0);

  if (file == MACH_PORT_NULL)
    return errno;
  err = file_set_translator (file, 0, FS_TRANS_SET, 0, 0, 0,
			     port, MACH_MSG_TYPE_MAKE_SEND);
  mach_port_deallocate (mach_task_self (), file);
  return err;
}

static void
open_node (void)
{
  int fd = open (node, O_RDONLY);

  if (fd >= 0)
    close (fd);
}

static void
remove_node (void)
{
  unlink (node);
}

static void
replace_translator (void)
{
  set_translator (node, mach_reply_port ());
}

static const char *directory;

static void
open_root (void)
{
  int fd = open (directory, O_RDONLY);

  if (fd >= 0)
    close (fd);
}

/* Write files and sync them, as long as SHARED->go is set.  */
static void
write_files (void)
{
  while (! shared->go)
    usleep (10 * 1000);

  while (shared->go)
    {
      int fd = open (other, O_CREAT | O_TRUNC | O_WRONLY, 0600);

      if (fd < 0 || write (fd, "x", 1) != 1 || fsync (fd) || close (fd))
	error (2, errno, "%s", other);
      shared->files++;
    }
}

static pid_t
run (void (*function) (void))
{
  pid_t pid = fork ();

  if (pid < 0)
    error (2, errno, "fork");
  if (pid == 0)
    {
      /* Do not stay for ever if our parent gives up.  */
      alarm (60);
      (*function) ();
      _exit (0);
    }
  return pid;
}

/* Let ASK make the file system send a request to the translator of NAME.
   Return whether the others can go on until that is answered.  */
static int
try (const char *what, const char *name, void (*ask) (void))
{
  union
  {
    mach_msg_header_t header;
    char space[16384];
  } request;
  mach_port_t control = mach_reply_port ();
  pid_t asker, writer;
  int files, status;
  error_t err;

  shared->go = shared->files = 0;
  err = set_translator (name, control);
  if (err)
    error (2, err, "cannot be the translator of %s", name);

  writer = run (write_files);
  asker = run (ask);

  err = mach_msg (&request.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0,
		  sizeof request, control, 30 * 1000, MACH_PORT_NULL);
  if (err)
    error (2, err, "%s: no request has come", what);

  shared->go = 1;
  sleep (seconds);
  files = shared->files;

  /* Give up the request and the port.  This ends every wait for us.  */
  mach_msg_destroy (&request.header);
  mach_port_mod_refs (mach_task_self (), control, MACH_PORT_RIGHT_RECEIVE,
		      -1);

  if (waitpid (asker, &status, 0) != asker)
    error (2, errno, "waitpid");
  if (waitpid (writer, &status, WNOHANG) == writer)
    error (2, 0, "%s: the writer has ended", what);
  shared->go = 0;
  if (waitpid (writer, &status, 0) != writer || status != 0)
    error (2, 0, "%s: the writer has failed", what);

  printf ("%s: %d files were written in %d seconds without an answer\n",
	  what, files, seconds);
  fflush (stdout);
  return files > 0;
}

static void
make_node (void)
{
  int fd = open (node, O_CREAT | O_EXCL | O_WRONLY, 0600);

  if (fd < 0 || close (fd))
    error (2, errno, "%s", node);
}

int
main (int argc, char **argv)
{
  struct stat st;
  int ok = 1;

  if (argc < 2)
    error (2, 0, "usage: transwait DIRECTORY [SECONDS]");
  if (argc > 2)
    seconds = atoi (argv[2]);

  /* What is asked for by name while the file system has to wait must not
     lead through it.  */
  directory = realpath (argv[1], NULL);
  if (! directory || chdir (directory) || stat (".", &st))
    error (2, errno, "%s", argv[1]);
  shared = mmap (0, sizeof *shared, PROT_READ | PROT_WRITE,
		 MAP_ANON | MAP_SHARED, -1, 0);
  if (shared == MAP_FAILED)
    error (2, errno, "mmap");

  unlink (node);
  make_node ();
  ok &= try ("opening the file", node, open_node);
  ok &= try ("another translator", node, replace_translator);
  ok &= try ("removing the file", node, remove_node);
  if (st.st_ino == 2)
    ok &= try ("opening the root", ".", open_root);

  unlink (node);
  unlink (other);
  return ! ok;
}
