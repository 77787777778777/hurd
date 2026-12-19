/* Function to wire down text and data (including from shared libraries)
   Copyright (C) 1996 Free Software Foundation, Inc.
   Written by Michael I. Bushnell, p/BSG.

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
   along with this program; if not, write to the Free Software
   Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111, USA. */

/* Wire down all the text and data (including from shared libraries)
   for the current program. */
error_t wire_task_self (void);

/* Wire down all memory currently allocated at START for LEN bytes. */
error_t wire_segment (vm_address_t start, vm_size_t len);

/* Stack size for threads created by a task that wires itself.
   wire_task_self wires future mappings too, so the default 8 MiB HTL
   stack of each new thread would be faulted in and wired down in full.
   The RPC and device server loops are shallow, so use a smaller stack. */
#define WIRED_THREAD_STACK_SIZE (256 * 1024)

/* Target size for the glibc Hurd signal/message thread's stack in wired
   tasks.  The signal thread is created with default pthread attributes,
   so its stack size comes from RLIMIT_STACK; wire_task_self() lowers
   RLIMIT_STACK to this value before the signal thread is created.
   Default is 512 KiB (vs 8 MiB default).  Wired tasks only; non-wired
   tasks keep 8 MiB.  Override at build time with
   -DWIRED_SIGNAL_STACK_SIZE=<n> or at runtime with
   HURD_WIRED_SIGNAL_STACK_SIZE=<n>. */
#ifndef WIRED_SIGNAL_STACK_SIZE
#define WIRED_SIGNAL_STACK_SIZE (512 * 1024)
#endif
