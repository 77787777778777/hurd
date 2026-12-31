/* Test the error paths of libtrivfs.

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

/* The program is linked with libtrivfs, and the calls which matter here go
   from the library to the functions __wrap_... below, which can fail in place
   of the real ones.  Each case makes one call fail.  The library must pass the
   error on, and hold afterwards what it held before, no more and no less.  A
   case has a process of its own, as a wrong one can end in a crash.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <hurd.h>
#include <hurd/iohelp.h>
#include <hurd/ports.h>
#include <hurd/trivfs.h>
#include <mach.h>
#include <refcount.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "libtrivfs/trivfs_fs_S.h"
#include "libtrivfs/trivfs_fsys_S.h"
#include "libtrivfs/trivfs_io_S.h"

int trivfs_fstype = FSTYPE_MISC;
int trivfs_fsid = 0;
int trivfs_support_read = 1;
int trivfs_support_write = 1;
int trivfs_support_exec = 0;
int trivfs_allow_open = O_READ | O_WRITE;

static struct trivfs_control *cntl;
static struct trivfs_protid *cred;
static mach_port_t node;	/* The underlying node.  Nobody serves it.  */

static int failed;

/* The call which is to fail, after how many which do not, and how.  */
static const char *faulty;
static int faulty_after;
static error_t faulty_err;

static void
fault (const char *call, int after, error_t err)
{
  faulty = call;
  faulty_after = after;
  faulty_err = err;
}

static error_t
fails (const char *call)
{
  if (! faulty || strcmp (call, faulty) != 0 || faulty_after-- > 0)
    return 0;
  faulty = NULL;
  return faulty_err;
}

/* What is there: made and not yet destroyed by the hooks.  */
static int protids, peropens;
/* Calls which released a name that was not there.  */
static int bad_releases;
static int utimes_calls;

/* The calls of the library.  */

#define WRAP(type, name, params)					      \
  extern type __real_##name params;					      \
  type __wrap_##name params;						      \
  type __wrap_##name params

WRAP (kern_return_t, mach_port_mod_refs,
      (ipc_space_t task, mach_port_name_t name, mach_port_right_t right,
       mach_port_delta_t delta))
{
  return (fails ("mach_port_mod_refs")
	  ?: __real_mach_port_mod_refs (task, name, right, delta));
}

WRAP (kern_return_t, mach_port_allocate,
      (ipc_space_t task, mach_port_right_t right, mach_port_name_t *name))
{
  return (fails ("mach_port_allocate")
	  ?: __real_mach_port_allocate (task, right, name));
}

WRAP (kern_return_t, mach_port_deallocate,
      (ipc_space_t task, mach_port_name_t name))
{
  kern_return_t err = __real_mach_port_deallocate (task, name);

  if (err && MACH_PORT_VALID (name))
    bad_releases++;
  return err;
}

WRAP (kern_return_t, mach_port_destroy,
      (ipc_space_t task, mach_port_name_t name))
{
  kern_return_t err = __real_mach_port_destroy (task, name);

  if (err && MACH_PORT_VALID (name))
    bad_releases++;
  return err;
}

WRAP (error_t, ports_create_port,
      (struct port_class *class, struct port_bucket *bucket, size_t size,
       void *result))
{
  return (fails ("ports_create_port")
	  ?: __real_ports_create_port (class, bucket, size, result));
}

WRAP (error_t, iohelp_dup_iouser,
      (struct iouser **clone, struct iouser *iouser))
{
  *clone = NULL;
  return (fails ("iohelp_dup_iouser")
	  ?: __real_iohelp_dup_iouser (clone, iouser));
}

WRAP (error_t, iohelp_create_complex_iouser,
      (struct iouser **user, const uid_t *uids, int nuids,
       const gid_t *gids, int ngids))
{
  *user = NULL;
  return (fails ("iohelp_create_complex_iouser")
	  ?: __real_iohelp_create_complex_iouser (user, uids, nuids,
						  gids, ngids));
}

WRAP (error_t, iohelp_reauth,
      (struct iouser **user, auth_t auth, mach_port_t rend,
       mach_port_t newright, int permit_failure))
{
  return (fails ("iohelp_reauth")
	  ?: __real_iohelp_dup_iouser (user, cred->user));
}

/* What the underlying node would answer.  */

WRAP (error_t, file_check_access, (file_t file, int *allowed))
{
  error_t err = fails ("file_check_access");

  if (! err)
    *allowed = O_READ | O_WRITE | O_EXEC;
  return err;
}

WRAP (error_t, io_restrict_auth,
      (io_t io, mach_port_t *new, const uid_t *uids,
       mach_msg_type_number_t nuids, const gid_t *gids,
       mach_msg_type_number_t ngids))
{
  error_t err = fails ("io_restrict_auth");

  if (! err)
    {
      *new = node;
      err = __real_mach_port_mod_refs (mach_task_self (), node,
				       MACH_PORT_RIGHT_SEND, 1);
    }
  return err;
}

WRAP (error_t, io_stat, (io_t io, io_statbuf_t *st))
{
  error_t err = fails ("io_stat");

  if (! err)
    memset (st, 0, sizeof *st);
  return err;
}

WRAP (error_t, file_utimens,
      (file_t file, struct timespec atime, struct timespec mtime))
{
  return EOPNOTSUPP;
}

WRAP (error_t, file_utimes,
      (file_t file, time_value_t atime, time_value_t mtime))
{
  utimes_calls++;
  return 0;
}

/* The user's part of a translator.  */

static error_t hook_err;	/* What the next hook returns.  */

static error_t
hook_result (void)
{
  error_t err = hook_err;

  hook_err = 0;
  return err;
}

static error_t
new_protid (struct trivfs_protid *new)
{
  error_t err = hook_result ();

  if (! err)
    protids++;
  return err;
}

static void
old_protid (struct trivfs_protid *old)
{
  protids--;
}

static error_t
new_peropen (struct trivfs_peropen *new)
{
  peropens++;
  return 0;
}

static void
old_peropen (struct trivfs_peropen *old)
{
  peropens--;
}

static error_t
no_answer (struct trivfs_control *control, struct iouser *user,
	   mach_port_t realnode, int *allowed)
{
  return EIO;
}

error_t (*trivfs_protid_create_hook) (struct trivfs_protid *) = new_protid;
void (*trivfs_protid_destroy_hook) (struct trivfs_protid *) = old_protid;
error_t (*trivfs_peropen_create_hook) (struct trivfs_peropen *) = new_peropen;
void (*trivfs_peropen_destroy_hook) (struct trivfs_peropen *) = old_peropen;
error_t (*trivfs_check_access_hook) (struct trivfs_control *,
				     struct iouser *, mach_port_t, int *);

void
trivfs_modify_stat (struct trivfs_protid *protid, io_statbuf_t *st)
{
}

error_t
trivfs_goaway (struct trivfs_control *control, int flags)
{
  return EOPNOTSUPP;
}

/* What there is before a case, and after it.  */

struct holdings
{
  int node_refs;		/* Send rights to the node.  */
  int cntl_refs;		/* References to CNTL.  */
  int peropen_refs;		/* References to the peropen of CRED.  */
  int names;			/* Names in our port space.  */
  int protids;
  int peropens;
  int bad_releases;
};

static struct holdings
look (void)
{
  struct holdings h = { .protids = protids, .peropens = peropens,
			.bad_releases = bad_releases };
  struct references refs;
  mach_port_urefs_t urefs;
  mach_port_t *names;
  mach_port_type_t *types;
  mach_msg_type_number_t n = 0, ntypes = 0;

  if (mach_port_get_refs (mach_task_self (), node, MACH_PORT_RIGHT_SEND,
			  &urefs) == 0)
    h.node_refs = urefs;
  refcounts_references (&cntl->pi.refcounts, &refs);
  h.cntl_refs = refs.hard;
  h.peropen_refs = refcount_references (&cred->po->refcnt);
  if (mach_port_names (mach_task_self (), &names, &n, &types, &ntypes) == 0)
    {
      munmap (names, n * sizeof *names);
      munmap (types, ntypes * sizeof *types);
    }
  h.names = n;
  return h;
}

static struct holdings before;

static void
expect (const char *call, error_t err, error_t wanted)
{
  if (err == wanted)
    return;
  printf ("  %s: %s instead of %s\n", call, err ? strerror (err) : "success",
	  strerror (wanted));
  failed = 1;
}

static void
same (const char *what, int was, int is)
{
  if (was == is)
    return;
  printf ("  %s: %d before, %d after\n", what, was, is);
  failed = 1;
}

static void
unchanged (void)
{
  struct holdings after = look ();

  same ("send rights to the node", before.node_refs, after.node_refs);
  same ("references to the control port", before.cntl_refs, after.cntl_refs);
  same ("references to the open", before.peropen_refs, after.peropen_refs);
  same ("names of ports", before.names, after.names);
  same ("protids by the hooks", before.protids, after.protids);
  same ("opens by the hooks", before.peropens, after.peropens);
  same ("releases of nothing", before.bad_releases, after.bad_releases);
}

static void
check (error_t err, const char *what)
{
  if (err)
    error (2, err, "%s", what);
}

static struct iouser *
some_user (void)
{
  struct iouser *user;

  check (iohelp_create_simple_iouser (&user, 1000, 1000), "user");
  return user;
}

static void
one_more_node (void)
{
  check (__real_mach_port_mod_refs (mach_task_self (), node,
				    MACH_PORT_RIGHT_SEND, 1), "node");
}

/* The cases.  */

/* trivfs_open fails: the user and the node still belong to its caller.  */
static void
open_fails (error_t err)
{
  struct iouser *user = some_user ();
  struct trivfs_protid *new;

  one_more_node ();
  before = look ();
  expect ("trivfs_open", trivfs_open (cntl, user, O_READ, node, &new), err);
  unchanged ();
  iohelp_free_iouser (user);
  mach_port_deallocate (mach_task_self (), node);
}

static void
open_hook (void)
{
  hook_err = EIO;
  open_fails (EIO);
}

static void
open_port (void)
{
  fault ("ports_create_port", 0, ENOMEM);
  open_fails (ENOMEM);
}

/* Open again what CRED has open.  */
static void
lookup_fails (error_t err)
{
  retry_type retry;
  string_t name;
  mach_port_t port;
  mach_msg_type_name_t type;

  before = look ();
  expect ("dir_lookup",
	  trivfs_S_dir_lookup (cred, MACH_PORT_NULL, 0, "",
			       O_READ | O_WRITE, 0, &retry, name, &port,
			       &type), err);
  unchanged ();
}

static void
lookup_access (void)
{
  fault ("file_check_access", 0, EIO);
  lookup_fails (EIO);
}

static void
lookup_access_hook (void)
{
  trivfs_check_access_hook = no_answer;
  lookup_fails (EIO);
}

static void
lookup_node (void)
{
  fault ("mach_port_mod_refs", 0, KERN_UREFS_OVERFLOW);
  lookup_fails (KERN_UREFS_OVERFLOW);
}

static void
lookup_hook (void)
{
  hook_err = EIO;
  lookup_fails (EIO);
}

static void
dup_fails (error_t err)
{
  struct trivfs_protid *new;

  before = look ();
  expect ("trivfs_protid_dup", trivfs_protid_dup (cred, &new), err);
  unchanged ();
}

static void
dup_user (void)
{
  fault ("iohelp_dup_iouser", 0, ENOMEM);
  dup_fails (ENOMEM);
}

static void
dup_node (void)
{
  fault ("mach_port_mod_refs", 0, KERN_UREFS_OVERFLOW);
  dup_fails (KERN_UREFS_OVERFLOW);
}

static void
dup_hook (void)
{
  hook_err = EIO;
  dup_fails (EIO);
}

/* Give up some of CRED's ids.  */
static void
restrict_fails (error_t err)
{
  uid_t id = 1000;
  mach_port_t port;
  mach_msg_type_name_t type;

  before = look ();
  expect ("io_restrict_auth",
	  trivfs_S_io_restrict_auth (cred, MACH_PORT_NULL, 0, &port, &type,
				     &id, 1, &id, 1), err);
  unchanged ();
}

static void
restrict_port (void)
{
  fault ("ports_create_port", 0, ENOMEM);
  restrict_fails (ENOMEM);
}

static void
restrict_node (void)
{
  fault ("io_restrict_auth", 0, EIO);
  restrict_fails (EIO);
}

static void
restrict_hook (void)
{
  hook_err = EIO;
  restrict_fails (EIO);
}

/* The client may have the new port when this fails.  So a port which has a user
   stays until nobody has a right to it any more: that is so here at once, and
   the library is told.  */
static void
reauth_fails (error_t err)
{
  mach_port_t rendezvous = mach_reply_port ();

  before = look ();
  expect ("io_reauthenticate",
	  trivfs_S_io_reauthenticate (cred, MACH_PORT_NULL, 0, rendezvous),
	  err);
  mach_msg_server_timeout (trivfs_demuxer, 0, cntl->protid_bucket->portset,
			   MACH_RCV_TIMEOUT, 100);
  unchanged ();
}

static void
reauth_user (void)
{
  fault ("iohelp_reauth", 0, ENOMEM);
  reauth_fails (ENOMEM);
}

static void
reauth_node (void)
{
  fault ("io_restrict_auth", 0, EIO);
  reauth_fails (EIO);
}

static void
reauth_hook (void)
{
  hook_err = EIO;
  reauth_fails (EIO);
}

/* The first open by somebody who is not root.  */
static void
getroot_fails (error_t err)
{
  uid_t id = 1000;
  retry_type retry;
  string_t name;
  mach_port_t port;
  mach_msg_type_name_t type;

  before = look ();
  expect ("fsys_getroot",
	  trivfs_S_fsys_getroot (cntl, MACH_PORT_NULL, 0, MACH_PORT_NULL,
				 &id, 1, &id, 1, O_READ | O_WRITE, &retry,
				 name, &port, &type), err);
  unchanged ();
}

static void
getroot_user (void)
{
  fault ("iohelp_create_complex_iouser", 0, ENOMEM);
  getroot_fails (ENOMEM);
}

static void
getroot_access (void)
{
  fault ("file_check_access", 0, EIO);
  getroot_fails (EIO);
}

static void
getroot_access_hook (void)
{
  trivfs_check_access_hook = no_answer;
  getroot_fails (EIO);
}

static void
getroot_hook (void)
{
  hook_err = EIO;
  getroot_fails (EIO);
}

/* No control port: the underlying node still belongs to the caller.  */
static void
control_fails (void)
{
  struct trivfs_control *new;

  one_more_node ();
  before = look ();
  expect ("trivfs_create_control",
	  trivfs_create_control (node, cntl->pi.class, cntl->pi.bucket,
				 cntl->protid_class, cntl->protid_bucket,
				 &new), KERN_RESOURCE_SHORTAGE);
  unchanged ();
}

static void
control_port (void)
{
  fault ("ports_create_port", 0, KERN_RESOURCE_SHORTAGE);
  control_fails ();
}

static void
control_filesys_id (void)
{
  fault ("mach_port_allocate", 0, KERN_RESOURCE_SHORTAGE);
  control_fails ();
}

static void
control_file_id (void)
{
  fault ("mach_port_allocate", 1, KERN_RESOURCE_SHORTAGE);
  control_fails ();
}

static void
times_stat (void)
{
  fault ("io_stat", 0, EIO);
  expect ("trivfs_set_atime", trivfs_set_atime (cntl), EIO);
  fault ("io_stat", 0, EIO);
  expect ("trivfs_set_mtime", trivfs_set_mtime (cntl), EIO);
  same ("times set", 0, utimes_calls);
}

static const struct
{
  const char *name;
  void (*run) (void);
} cases[] =
  {
    { "open: the hook fails", open_hook },
    { "open: no port", open_port },
    { "reopen: the node does not say what is allowed", lookup_access },
    { "reopen: nor does the hook", lookup_access_hook },
    { "reopen: no more references to the node", lookup_node },
    { "reopen: the hook fails", lookup_hook },
    { "duplicate: no memory for the user", dup_user },
    { "duplicate: no more references to the node", dup_node },
    { "duplicate: the hook fails", dup_hook },
    { "restrict: no port", restrict_port },
    { "restrict: the node refuses", restrict_node },
    { "restrict: the hook fails", restrict_hook },
    { "reauthenticate: no memory for the user", reauth_user },
    { "reauthenticate: the node refuses", reauth_node },
    { "reauthenticate: the hook fails", reauth_hook },
    { "first open: no memory for the user", getroot_user },
    { "first open: the node does not say what is allowed", getroot_access },
    { "first open: nor does the hook", getroot_access_hook },
    { "first open: the hook fails", getroot_hook },
    { "control port: none", control_port },
    { "control port: no file system id", control_filesys_id },
    { "control port: no file id", control_file_id },
    { "times: the node does not say what they are", times_stat },
  };

#define NCASES ((int) (sizeof cases / sizeof cases[0]))

/* Seconds for one case.  */
#define TIMEOUT 20

int
main (int argc, char **argv)
{
  char number[16];
  int bad = 0;

  setvbuf (stdout, NULL, _IOLBF, 0);

  if (argc == 2)
    {
      alarm (TIMEOUT);
      check (mach_port_allocate (mach_task_self (), MACH_PORT_RIGHT_RECEIVE,
				 &node), "node");
      /* One for the control port, one for CRED.  */
      check (mach_port_insert_right (mach_task_self (), node, node,
				     MACH_MSG_TYPE_MAKE_SEND), "node");
      one_more_node ();
      check (trivfs_create_control (node, NULL, NULL, NULL, NULL, &cntl),
	     "control port");
      check (trivfs_open (cntl, some_user (), O_READ, node, &cred), "open");
      cases[atoi (argv[1])].run ();
      return failed;
    }

  for (int i = 0; i < NCASES; i++)
    {
      int status;
      pid_t child = fork ();

      if (child < 0)
	error (2, errno, "fork");
      if (child == 0)
	{
	  snprintf (number, sizeof number, "%d", i);
	  execl (argv[0], argv[0], number, NULL);
	  error (2, errno, "%s", argv[0]);
	}
      if (waitpid (child, &status, 0) < 0)
	error (2, errno, "waitpid");
      if (WIFSIGNALED (status))
	printf ("  %s\n", strsignal (WTERMSIG (status)));
      printf ("%s: %s\n", status ? "FAIL" : "PASS", cases[i].name);
      bad |= status;
    }
  return bad != 0;
}
