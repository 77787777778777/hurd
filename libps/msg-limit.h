/* A mach_msg for generated RPC stubs whose send can time out: it gives
   back the port rights which a pseudo-receive left in the message.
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

   You should have received a copy of the GNU General Public License
   along with the GNU Hurd; see the file COPYING.  If not, write to the
   Free Software Foundation, 675 Mass Ave, Cambridge, MA 02139, USA.  */

#ifndef MSG_LIMIT_H
#define MSG_LIMIT_H

#include <mach.h>

/* The copy in libps is private to the library; proc and term each compile
   their own copy of msg-limit.c.  */
extern mach_msg_return_t msg_limit_mach_msg (mach_msg_header_t *msg,
					     mach_msg_option_t option,
					     mach_msg_size_t send_size,
					     mach_msg_size_t rcv_size,
					     mach_port_t rcv_name,
					     mach_msg_timeout_t timeout,
					     mach_port_t notify)
  __attribute__ ((visibility ("hidden")));

#endif
