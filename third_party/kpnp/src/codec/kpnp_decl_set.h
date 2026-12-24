/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The check of a declaration set (kpnp/codec/decl.h) that kpnp_decl_write_next makes, for the levels above that
   judge a set before they write it. */

#ifndef KPNP_DECL_SET_H
#define KPNP_DECL_SET_H

#include "kpnp/codec/decl.h"

/* 11.1: the set the caller gives: its size and pad, the level it describes (present, of its size), and an accessor
   for every list that is not empty; KPNP_E_INVALID or KPNP_E_STRUCT_SIZE for the first that fails. s is not
   NULL. */
kpnp_result kpnp_decl_set_check(const kpnp_decl_set *s);

#endif /* KPNP_DECL_SET_H */
