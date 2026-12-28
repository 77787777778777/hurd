/* What libports keeps in front of every port_info.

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
   with the GNU Hurd.  If not, see <http://www.gnu.org/licenses/>.  */

#ifndef _HURD_PORTS_HEAD_
#define _HURD_PORTS_HEAD_

#include <mach.h>

struct port_info;

/* Not a part of struct port_info, so that its layout stays as it is.  */
struct port_head
{
  /* The messages of the port for which the loops of libports have taken a
     reference.  Compared with the number of messages which the kernel has
     handed out for the port.  */
  mach_port_seqno_t looked_up;
  /* Not zero once the receive right has been moved, replaced or destroyed:
     the two numbers then say nothing about each other.  PORTS_UNNAMED once
     a right which was destroyed has been waited out, so that no thread can
     hold a message with this payload any more.  */
  int uncounted;
} __attribute__ ((aligned));

#define PORTS_UNNAMED 2

static inline struct port_head *
_ports_head (struct port_info *pi)
{
  return (struct port_head *) pi - 1;
}

/* Call this after the reference has been taken.  */
static inline void
_ports_count_message (struct port_info *pi)
{
  __atomic_add_fetch (&_ports_head (pi)->looked_up, 1, __ATOMIC_RELEASE);
}

static inline void
_ports_stop_counting (struct port_info *pi)
{
  __atomic_store_n (&_ports_head (pi)->uncounted, 1, __ATOMIC_RELEASE);
}

/* Free the memory of PI, which has been cleaned up, once no thread can hold a
   message with PI as its payload any more.  */
void _ports_port_free_deferred (struct port_info *);

#endif	/* _HURD_PORTS_HEAD_ */
