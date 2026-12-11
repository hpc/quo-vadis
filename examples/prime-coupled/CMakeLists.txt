# -*- Mode: C++; c-basic-offset:4; indent-tabs-mode:nil -*-
#
# Copyright (c)      2026 Triad National Security, LLC
#                         All rights reserved.
#
# This file is part of the quo-vadis project. See the LICENSE file at the
# top-level directory of this distribution.
#

################################################################################
################################################################################
if(MPI_FOUND AND OPENMP_FOUND)
    add_executable(
        example-prime-coupled
        example-prime-coupled.cc
    )

    target_link_libraries(
        example-prime-coupled
        quo-vadis-mpi
        OpenMP::OpenMP_CXX
    )
endif()

# vim: ts=4 sts=4 sw=4 expandtab
