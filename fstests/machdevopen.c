/* An emulation's error answer is kept, and the kernel is asked when no
   emulation knows the device
   Copyright (C) 2026 Free Software Foundation, Inc.

   This file is part of the GNU Hurd.

   The GNU Hurd is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 2, or (at your option)
   any later version.

   The GNU Hurd is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with the GNU Hurd; see the file COPYING.  If not, write to the
   Free Software Foundation, 675 Mass Ave, Cambridge, MA 02139, USA.  */

/* machdevopen: register an emulation with libmachdev whose open answers
   D_READ_ONLY for one name and D_NO_SUCH_DEVICE for every other, and open
   devices on the master port of the program's own trivfs control port.

   device_open of the first name must return D_READ_ONLY: the emulation
   knows that device and refused it.  If the kernel is asked after that,
   it does not know the device and answers D_NO_SUCH_DEVICE, and the reason
   is lost.  device_open of a name no emulation knows must reach the kernel
   all the same: it answers D_NO_SUCH_DEVICE for the second name, and
   "time", which only the kernel has, must open.

   Exit status 1 when an answer is not what it should be.  */

#include <errno.h>
#include <error.h>
#include <device/device.h>
#include <hurd.h>
#include <hurd/ports.h>
#include <hurd/trivfs.h>
#include <mach.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "libmachdev/machdev.h"
#include "libmachdev/trivfs_server.h"

/* The name the emulation answers D_READ_ONLY for.  */
static const char refused_name[] = "machdevopen-refused";
/* A name no emulation knows and the kernel does not have.  */
static const char unknown_name[] = "machdevopen-unknown";
/* A device that only the kernel has.  */
static const char kernel_name[] = "time";

static io_return_t
emulation_open (mach_port_t reply_port, mach_msg_type_name_t reply_port_type,
		dev_mode_t mode, const char *name, device_t *devp,
		mach_msg_type_name_t *devicePoly)
{
  if (strcmp (name, refused_name) == 0)
    return D_READ_ONLY;
  return D_NO_SUCH_DEVICE;
}

static struct machdev_device_emulation_ops emulation =
{
  .open = emulation_open,
};

static int failed;

/* Print the answer to one open, and remember whether it is the one
   wanted.  */
static void
check (const char *name, error_t got, error_t wanted)
{
  if (got == wanted)
    printf ("%s: %d: ok\n", name, got);
  else
    {
      printf ("%s: %d, wanted %d: FAILED\n", name, got, wanted);
      failed = 1;
    }
}

int
main (int argc, char **argv)
{
  struct trivfs_control *control;
  mach_port_t master, device;
  pthread_t thread;
  error_t err;

  port_bucket = ports_create_bucket ();
  trivfs_cntl_class = ports_create_class (trivfs_clean_cntl, 0);
  trivfs_protid_class = ports_create_class (trivfs_clean_protid, 0);
  if (!port_bucket || !trivfs_cntl_class || !trivfs_protid_class)
    error (2, errno, "creating the port classes");

  err = trivfs_create_control (MACH_PORT_NULL, trivfs_cntl_class, port_bucket,
			       trivfs_protid_class, NULL, &control);
  if (err)
    error (2, err, "trivfs_create_control");

  machdev_register (&emulation);
  machdev_device_init ();

  err = pthread_create (&thread, NULL, machdev_trivfs_server_loop_forever,
			NULL);
  if (err)
    error (2, err, "pthread_create");

  master = ports_get_send_right (&control->pi);

  err = device_open (master, D_READ, refused_name, &device);
  check (refused_name, err, D_READ_ONLY);

  err = device_open (master, D_READ, unknown_name, &device);
  check (unknown_name, err, D_NO_SUCH_DEVICE);

  err = device_open (master, D_READ, kernel_name, &device);
  check (kernel_name, err, 0);

  return failed;
}
