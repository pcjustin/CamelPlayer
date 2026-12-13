// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

// MSVC's lock annotations, which its standard headers bring in; clang has no use for them here.
#define _Guarded_by_(lock)
#define _Requires_lock_held_(lock)
#define _No_competing_thread_
