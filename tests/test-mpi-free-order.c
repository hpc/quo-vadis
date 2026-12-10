/* -*- Mode: C; c-basic-offset:4; indent-tabs-mode:nil -*- */

/**
 * @file test-mpi-free-order.c
 *
 * Test that a subscope is usable after its parent scope is freed.
 *
 * A subscope is valid until the caller frees it. Freeing the parent scope does
 * not change the group, the barrier, the MPI communicator, or the ability to
 * split the subscope.
 */

#include "quo-vadis-mpi.h"
#include "common-test-utils.h"

int
main(
    int argc,
    char **argv
) {
    ctu_mpi_check(MPI_Init(&argc, &argv));

    qv_scope_t *base_scope;
    ctu_check(
        qv_mpi_scope(
            MPI_COMM_WORLD, QV_SCOPE_USER, QV_SCOPE_FLAG_NONE, &base_scope
        )
    );

    qv_scope_t *sub_scope;
    ctu_check(qv_split_at(base_scope, QV_HW_CORE, QV_SPLIT_AUTO, &sub_scope));

    // Free the parent first. The subscope is still allocated.
    ctu_check(qv_free(base_scope));

    // The group and the barrier of the subscope still work.
    int sub_size, sub_rank;
    ctu_check(qv_group_size(sub_scope, &sub_size));
    ctu_check(qv_group_rank(sub_scope, &sub_rank));
    ctu_check(qv_barrier(sub_scope));

    // The communicator of the subscope is still valid, so it can be duplicated.
    MPI_Comm sub_comm;
    ctu_check(qv_mpi_comm_dup(sub_scope, &sub_comm));

    int comm_size, comm_rank;
    ctu_mpi_check(MPI_Comm_size(sub_comm, &comm_size));
    ctu_mpi_check(MPI_Comm_rank(sub_comm, &comm_rank));
    ctu_assert(
        comm_size == sub_size && comm_rank == sub_rank,
        "Duplicated communicator (size=%d, rank=%d) does not match the "
        "group (size=%d, rank=%d)", comm_size, comm_rank, sub_size, sub_rank
    );
    ctu_mpi_check(MPI_Comm_free(&sub_comm));

    // The subscope can be split again.
    qv_scope_t *subsub_scope;
    ctu_check(qv_split_at(sub_scope, QV_HW_PU, QV_SPLIT_AUTO, &subsub_scope));
    ctu_check(qv_barrier(subsub_scope));
    ctu_check(qv_free(subsub_scope));

    ctu_check(qv_free(sub_scope));

    ctu_mpi_check(MPI_Finalize());

    return EXIT_SUCCESS;
}

/*
 * vim: ft=cpp ts=4 sts=4 sw=4 expandtab
 */
