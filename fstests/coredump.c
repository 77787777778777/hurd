/* Core files of programs with few and with many regions of memory.
   Copyright (C) 2026 Free Software Foundation, Inc.

   This file is part of the GNU Hurd.

   The GNU Hurd is free software; you can redistribute it and/or modify it
   under the terms of the GNU General Public License as published by the
   Free Software Foundation; either version 2, or (at your option) any
   later version.

   The GNU Hurd is distributed in the hope that it will be useful, but
   WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   General Public License for more details.

   You should have received a copy of the GNU General Public License along
   with the GNU Hurd; see the file COPYING.  If not, write to the Free
   Software Foundation, 675 Mass Ave, Cambridge, MA 02139, USA.  */

/* coredump [REGIONS]... lets programs with so many regions crash, three at
   once (without arguments first with 10, then with 2000, then with 10
   again).  Each has to end within the time limit, with a core file which
   has all the regions.  Three, because the crash server serves only one of
   them on its main thread, which has a larger stack than the others.

   The crash server has to write core files, as "crash --dump-core" does;
   the variable CRASHSERVER can name another one than /servers/crash.  The
   files are made in the current directory.  Exit status 1 when a case
   failed.  */

#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define PROGRAMS 3

static char name[] = "coredump.core-0";
static const char big_name[] = "coredump.big";
static size_t page;

/* How many of the REGIONS pages at MEMORY are in the core file, each as a
   region of its own: those with an odd number with their contents, the
   others are read only and have none there.  */
static unsigned int
found (const char *memory, unsigned int regions)
{
  ElfW(Ehdr) hdr;
  ElfW(Phdr) ph;
  unsigned int good = 0, number;
  int fd = open (name, O_RDONLY);

  if (fd < 0 || pread (fd, &hdr, sizeof hdr, 0) != sizeof hdr)
    {
      printf (", no core file");
      hdr.e_phnum = 0;
    }
  for (unsigned int i = 0; i < hdr.e_phnum; i++)
    {
      if (pread (fd, &ph, sizeof ph, hdr.e_phoff + i * sizeof ph) != sizeof ph)
	break;
      number = (ph.p_vaddr - (ElfW(Addr)) memory) / page;
      if (ph.p_type != PT_LOAD || ph.p_vaddr < (ElfW(Addr)) memory
	  || number >= regions || ph.p_memsz != page)
	continue;
      if (number % 2 == 0)
	good += ph.p_flags == PF_R && ph.p_filesz == 0;
      else
	{
	  unsigned int word = 0;

	  good += (ph.p_flags == (PF_R | PF_W) && ph.p_filesz == page
		   && pread (fd, &word, sizeof word, ph.p_offset) == sizeof word
		   && word == number);
	}
    }
  if (fd >= 0)
    close (fd);
  return good;
}

static unsigned int
found_big (const char *memory, size_t bytes)
{
  ElfW(Ehdr) hdr;
  ElfW(Phdr) ph;
  unsigned int good = 0, number, pages = bytes / page;
  int fd = open (big_name, O_RDONLY);

  if (fd < 0 || pread (fd, &hdr, sizeof hdr, 0) != sizeof hdr)
    {
      printf (", no core file");
      return 0;
    }
  for (unsigned int i = 0; i < hdr.e_phnum; i++)
    {
      if (pread (fd, &ph, sizeof ph, hdr.e_phoff + i * sizeof ph) != sizeof ph)
	break;
      if (ph.p_type != PT_LOAD || ph.p_vaddr != (ElfW(Addr)) memory
	  || ph.p_memsz != bytes)
	continue;
      if (ph.p_filesz != bytes)
	break;
      for (number = 0; number < pages; number++)
	{
	  unsigned int word = 0;

	  if (pread (fd, &word, sizeof word,
		     ph.p_offset + number * page) == sizeof word
	      && word == number)
	    good++;
	}
      break;
    }
  close (fd);
  return good;
}

static int
run_big (void)
{
  size_t bytes = 16ul * 1024 * 1024;
  unsigned int pages = bytes / page, number, good;
  char *memory;
  pid_t pid;
  int status = 0, left = 900, ended = 0, ok;

  unlink (big_name);
  memory = mmap (NULL, bytes, PROT_READ | PROT_WRITE,
		 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (memory == MAP_FAILED)
    {
      perror ("mmap");
      return 0;
    }
  for (number = 0; number < pages; number++)
    *(unsigned int *) (memory + number * page) = number;

  pid = fork ();
  if (pid == 0)
    {
      setenv ("COREFILE", big_name, 1);
      setrlimit (RLIMIT_CORE,
		 &(struct rlimit) { RLIM_INFINITY, RLIM_INFINITY });
      raise (SIGSEGV);
      _exit (0);
    }
  while (left > 0)
    {
      if (waitpid (pid, &status, WNOHANG) != 0)
	{
	  ended = 1;
	  break;
	}
      usleep (100000);
      left--;
    }

  printf ("16 MiB region: ");
  if (! ended)
    {
      kill (pid, SIGKILL);
      waitpid (pid, &status, 0);
      printf ("the program did not end in 90 s: FAIL\n");
      ok = 0;
    }
  else
    {
      ok = WIFSIGNALED (status) && WTERMSIG (status) == SIGSEGV
	&& WCOREDUMP (status);
      printf ("ended with status %#x", status);
      good = found_big (memory, bytes);
      ok &= good == pages;
      printf (", %u of %u pages in the core file: %s\n",
	      good, pages, ok ? "ok" : "FAIL");
    }
  unlink (big_name);
  munmap (memory, bytes);
  return ok;
}

static int
run (unsigned int regions)
{
  int status[PROGRAMS], ended[PROGRAMS] = { 0 }, left = 600, ok = 1, i;
  unsigned int number;
  pid_t pid[PROGRAMS];
  char *memory = mmap (NULL, regions * page, PROT_READ | PROT_WRITE,
		       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

  if (memory == MAP_FAILED)
    {
      perror ("mmap");
      return 0;
    }
  for (number = 0; number < regions; number++)
    {
      *(unsigned int *) (memory + number * page) = number;
      if (number % 2 == 0
	  && mprotect (memory + number * page, page, PROT_READ))
	{
	  perror ("mprotect");
	  return 0;
	}
    }

  for (i = 0; i < PROGRAMS; i++)
    {
      name[strlen (name) - 1] = '0' + i;
      unlink (name);
      pid[i] = fork ();
      if (pid[i] == 0)
	{
	  setenv ("COREFILE", name, 1);
	  setrlimit (RLIMIT_CORE,
		     &(struct rlimit) { RLIM_INFINITY, RLIM_INFINITY });
	  raise (SIGSEGV);
	  _exit (0);
	}
    }
  for (; left > 0; left--)
    {
      int running = 0;

      for (i = 0; i < PROGRAMS; i++)
	{
	  if (! ended[i])
	    ended[i] = waitpid (pid[i], &status[i], WNOHANG) != 0;
	  running += ! ended[i];
	}
      if (running == 0)
	break;
      usleep (100000);
    }

  for (i = 0; i < PROGRAMS; i++)
    {
      printf ("%5u regions: ", regions);
      name[strlen (name) - 1] = '0' + i;
      if (! ended[i])
	{
	  kill (pid[i], SIGKILL);
	  waitpid (pid[i], &status[i], 0);
	  printf ("the program did not end in 60 s: FAIL\n");
	  ok = 0;
	}
      else
	{
	  int right = WIFSIGNALED (status[i]) && WTERMSIG (status[i]) == SIGSEGV
	    && WCOREDUMP (status[i]);

	  printf ("ended with status %#x", status[i]);
	  number = found (memory, regions);
	  right &= number == regions;
	  printf (", %u in the core file: %s\n", number, right ? "ok" : "FAIL");
	  ok &= right;
	}
      unlink (name);
    }
  munmap (memory, regions * page);
  return ok;
}

int
main (int argc, char **argv)
{
  static const unsigned int regions[] = { 10, 2000, 10 };
  int i, failed = 0;

  page = getpagesize ();
  signal (SIGSEGV, SIG_DFL);
  for (i = 1; i < argc; i++)
    failed |= ! run (atoi (argv[i]));
  if (argc == 1)
    for (i = 0; i < 3; i++)
      failed |= ! run (regions[i]);
  failed |= ! run_big ();
  return failed;
}
