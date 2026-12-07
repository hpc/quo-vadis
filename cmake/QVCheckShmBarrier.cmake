#
# Copyright (c)      2026 Triad National Security, LLC
#                         All rights reserved.
#
# This file is part of the quo-vadis project. See the LICENSE file at the
# top-level directory of this distribution.
#

# Check that the system provides what the shared-memory barrier in qvi-mpi.cc
# needs: the Linux futex header, POSIX shared memory (shm_open), getrandom, and
# std::atomic_ref. If any check fails, QVI_HAVE_SHM_BARRIER stays unset and
# qvi-mpi.cc uses the MPI-only barrier.

include(CheckIncludeFileCXX)
include(CheckCXXSourceCompiles)

set(QVI_SHM_LIBRARIES "")
set(QVI_SAVED_CMAKE_REQUIRED_FLAGS "${CMAKE_REQUIRED_FLAGS}")
set(QVI_SAVED_CMAKE_REQUIRED_LIBRARIES "${CMAKE_REQUIRED_LIBRARIES}")
set(CMAKE_REQUIRED_FLAGS "-std=c++20")

check_include_file_cxx(linux/futex.h QVI_HAVE_LINUX_FUTEX_H)

# shm_open lives in libc since glibc 2.34. Older systems need librt.
set(QVI_SHM_OPEN_SOURCE
"
#include <fcntl.h>
#include <sys/mman.h>
int main() { return shm_open(\"/qvi-check\", O_RDWR, 0); }
"
)
check_cxx_source_compiles("${QVI_SHM_OPEN_SOURCE}" QVI_HAVE_SHM_OPEN)
if(NOT QVI_HAVE_SHM_OPEN)
    set(CMAKE_REQUIRED_LIBRARIES rt)
    check_cxx_source_compiles("${QVI_SHM_OPEN_SOURCE}" QVI_HAVE_SHM_OPEN_RT)
    set(CMAKE_REQUIRED_LIBRARIES "${QVI_SAVED_CMAKE_REQUIRED_LIBRARIES}")
    if(QVI_HAVE_SHM_OPEN_RT)
        set(QVI_SHM_LIBRARIES rt)
    endif()
endif()

check_cxx_source_compiles(
"
#include <sys/random.h>
int main() { unsigned long v = 0; return getrandom(&v, sizeof(v), 0) < 0; }
"
    QVI_HAVE_GETRANDOM
)

# libc++ before LLVM 19 does not provide std::atomic_ref.
check_cxx_source_compiles(
"
#include <atomic>
#include <cstdint>
int main() {
    uint32_t word = 0;
    std::atomic_ref<uint32_t> ref(word);
    static_assert(std::atomic_ref<uint32_t>::is_always_lock_free);
    return ref.fetch_add(1) == 0 ? 0 : 1;
}
"
    QVI_HAVE_ATOMIC_REF
)

set(CMAKE_REQUIRED_FLAGS "${QVI_SAVED_CMAKE_REQUIRED_FLAGS}")
unset(QVI_SAVED_CMAKE_REQUIRED_FLAGS)
unset(QVI_SAVED_CMAKE_REQUIRED_LIBRARIES)

if(QVI_HAVE_LINUX_FUTEX_H AND
   (QVI_HAVE_SHM_OPEN OR QVI_HAVE_SHM_OPEN_RT) AND
   QVI_HAVE_GETRANDOM AND QVI_HAVE_ATOMIC_REF)
    set(QVI_HAVE_SHM_BARRIER 1)
else()
    set(QVI_HAVE_SHM_BARRIER 0)
    message(
        STATUS
        "Shared-memory barrier is not available. Using the MPI-only barrier."
    )
endif()

# vim: ts=4 sts=4 sw=4 expandtab
