/* -*- Mode: C; c-basic-offset:4; indent-tabs-mode:nil -*- */
/*
 * Copyright (c) 2020-2026 Triad National Security, LLC
 *                         All rights reserved.
 *
 * Copyright (c) 2020-2021 Lawrence Livermore National Security, LLC
 *                         All rights reserved.
 *
 * Copyright (c) 2022      Inria.
 *                         All rights reserved.
 *
 * Copyright (c) 2022      Bordeaux INP.
 *                         All rights reserved.
 *
 * This file is part of the quo-vadis project. See the LICENSE file at the
 * top-level directory of this distribution.
 */

/**
 * @file quo-vadis.h
 *
 * @par Groups, nodes, and numbering
 * Read this section before you use the functions below. It states rules that
 * apply to every function in this file.
 *
 * A scope has a set of hardware resources and a group of tasks. The group of a
 * scope is the set of tasks that share the caller's node. A group never spans
 * two nodes. Each node has its own daemon and its own view of the hardware.
 * No function gives a view of the whole job.
 *
 * Group ranks and group sizes are node-local. qv_group_size() and
 * qv_group_rank() count and number only the tasks of the group that run on
 * the caller's node. They are not a size and a rank in the whole job. For
 * example, if a job has 8 tasks on node A and 4 tasks on node B, then
 * qv_group_size() returns 8 on node A and 4 on node B. Both nodes number their
 * tasks from 0.
 *
 * Collective functions are collective over the group of the scope, so over one
 * node at a time. This applies to qv_barrier(), qv_split(), and
 * qv_split_at(). Tasks on different nodes do not take part in the same call.
 * Colors and piece counts that you pass to a split are compared only among the
 * tasks of one node.
 *
 * Hardware counts are per node. qv_hw_count() counts the hardware objects of
 * the caller's node that lie completely inside the scope. If your code needs a
 * job-wide total, add the counts of the nodes yourself.
 *
 * Hardware numbering follows these rules:
 *  - Hardware objects are numbered in the logical order of hwloc. The
 *    numbering is for the whole node. It does not restart at the start of a
 *    scope.
 *  - A bind string lists the logical index of each processing unit (PU), which
 *    is a hardware thread. It does not list core numbers. On a node with
 *    SMT, one core has several PUs. See QV_BIND_STRING_LOGICAL.
 *  - A device index is relative to the scope. Index 0 is the first device of
 *    that type in the scope. See qv_dev_id().
 */

#ifndef QUO_VADIS_H
#define QUO_VADIS_H

#ifdef __cplusplus
extern "C" {
#endif

/** Convenience definition. */
#define QUO_VADIS 1

/** Opaque quo-vadis scope. */
struct qv_scope;
typedef struct qv_scope qv_scope_t;

/**
 * Return codes.
 */
enum {
    /** Success. */
    QV_SUCCESS = 0,
    /** Success, but shut down. */
    QV_SUCCESS_SHUTDOWN,
    /** Unspecified error. */
    QV_ERR,
    /** Environment error. */
    QV_ERR_ENV,
    /** Internal library error. */
    QV_ERR_INTERNAL,
    /** File I/O error. */
    QV_ERR_FILE_IO,
    /** System error. */
    QV_ERR_SYS,
    /** Out of resources. */
    QV_ERR_OOR,
    /** Invalid argument. */
    QV_ERR_INVLD_ARG,
    /** Hardware locality (hwloc) error. */
    QV_ERR_HWLOC,
    /** MPI error. */
    QV_ERR_MPI,
    /** Remote procedure call error. */
    QV_ERR_RPC,
    /** Operation not supported. */
    QV_ERR_NOT_SUPPORTED,
    /** Requested item not found. */
    QV_ERR_NOT_FOUND,
    /** Scope split error. */
    QV_ERR_SPLIT,
    /** Resources unavailable. */
    QV_ERR_UNAVAILABLE
};

/**
 * Intrinsic scope types.
 *
 * The resources of an intrinsic scope are the resources of the caller's node.
 * An intrinsic scope never includes resources of another node.
 */
typedef enum {
    /**
     * Include all system resources, including those disallowed by mechanisms
     * such as Linux cgroups. Use this type with care.
     */
    QV_SCOPE_SYSTEM = 0,
    /**
     * Includes all allowed resources on the system. For example, if cgroups are
     * used, using this type will result in a scope containing only resources
     * allowed in the encompassing cgroup.
     */
    QV_SCOPE_USER,
    /**
     * Includes the union of resources available to the calling processes. For
     * example, if the calling processes are bound to a strict subset of the
     * available system resources, then the resulting scope will include
     * strictly that subset. The union is over the processes of the group, so
     * over the processes on the caller's node.
     */
    QV_SCOPE_JOB,
    /**
     * Like QV_SCOPE_USER, but the group comprises only the calling process.
     * The group size is 1 and the group rank is 0.
     */
    QV_SCOPE_PROCESS
} qv_scope_intrinsic_t;

/**
 * Intrinsic scope flags that influence *_scope_get() behavior.
 *
 * Note to developers: long long is guaranteed to be at least 64 bits,
 * which should be plenty for our needs.
 */
typedef long long qv_scope_flags_t;

/**
 * Empty flags, get scope with default behavior.
 */
#define QV_SCOPE_FLAG_NONE           (0LL)

/**
 * Disable use of SMT. Use this flag when you create an intrinsic scope.
 * Subscopes inherit the setting.
 */
#define QV_SCOPE_FLAG_NO_SMT         (1LL << 0)

/**
 * Attempt to create with resources with high affinity to the parent.
 *
 * Ignored: not yet implemented.
 */
#define QV_SCOPE_FLAG_HINT_CLOSE     (1LL << 1)

/**
 * TODO(skg) Ignored: not yet implemented.
 */
#define QV_SCOPE_FLAG_HINT_EXCLUSIVE (1LL << 2)

/**
 * Hardware object types.
 */
typedef enum {
    /** The node (one machine). */
    QV_HW_MACHINE = 0,
    /** A processor package (a socket). */
    QV_HW_PACKAGE,
    /** A core. A core can have more than one PU if the node has SMT. */
    QV_HW_CORE,
    /** A processing unit (a hardware thread). */
    QV_HW_PU,
    QV_HW_L1CACHE,
    QV_HW_L2CACHE,
    QV_HW_L3CACHE,
    QV_HW_L4CACHE,
    QV_HW_L5CACHE,
    /** A NUMA domain. */
    QV_HW_NUMANODE,
    /**
     * Device types. The count of a device type is the number of devices in
     * the scope. A node without such devices has a count of 0. QV_HW_GPU is
     * always 0 if the library has no GPU support.
     */
    QV_HW_GPU,
    QV_HW_NIC,
    /** Sentinel value. */
    QV_HW_LAST
} qv_hw_type_t;

/**
 * Binding string representation format flags.
 */
typedef int qv_bind_string_flags_t;

/**
 * Output the logical binding.
 *
 * The string is the letter "L" followed by a list of hwloc logical indexes of
 * PUs (hardware threads), for example "L0-5" or "L0,2-3". The indexes number
 * the PUs of the whole node. They do not restart at the start of the scope.
 * They are not core numbers.
 */
#define QV_BIND_STRING_LOGICAL  (1 << 0)

/**
 * Output the physical (OS) binding.
 *
 * The string is the letter "P" followed by a list of OS processor numbers,
 * for example "P0-5". If you set both flags, the string has both lists
 * separated by " ; ", the logical list first.
 */
#define QV_BIND_STRING_PHYSICAL (1 << 1)

/**
 * Automatic grouping options for qv_split() and qv_split_at(). The
 * following values can be used instead of group_id to influence how automatic
 * task grouping is accomplished.
 *
 * A split is collective over the group of the scope, so over the tasks of one
 * node. The grouping applies to the tasks of each node separately. Tasks on
 * different nodes never share a piece.
 */
enum {
    /**
     * Constant used to indicate undefined or unknown integer value. This means
     * that the caller will not be considered in the split, and therefore
     * receive no subscope (a NULL scope is returned to the caller). The caller
     * must still make the split call, because the call is collective.
     */
    QV_SPLIT_UNDEFINED = -1,
    /**
     * Split and group the provided group automatically. This option attempts to
     * provide a reasonable grouping and splitting based on the resources being
     * split, the requested split size, and the group size. The goal is to make
     * use of the available parent resources sensibly without requiring the
     * caller to select a specific splitting strategy.
     */
    QV_SPLIT_AUTO = -2,
    /**
     * Split the provided group by packing tasks together as tightly as
     * possible onto resources before moving on to the next resource.
     */
    QV_SPLIT_PACKED = -3,
    /**
     * Split the provided group by spreading tasks across the available
     * resources as evenly as possible.
     */
    QV_SPLIT_SPREAD = -4,
    /**
     * Split the provided group by attempting to preserve tasks' current
     * affinities (at time of the split call) as much as possible.
     */
    QV_SPLIT_CLOSE = -5
};

/**
 * Device identifier types.
 */
typedef enum {
    /**
     * Universally Unique Identifier (UUID) string:
     * GPU-00000000-0000-0000-0000-000000000000.
     */
    QV_DEV_ID_UUID = 0,
    /**
     * PCI bus identifier string: 0000:00:00.0.
     */
    QV_DEV_ID_PCI_BUS_ID,
    /**
     * Logical device number (ordinal) as a string. The number is node-wide,
     * so it does not restart at the start of a scope. It is the decimal digits
     * of the hwloc device name (for example, 2 for "rsmi2"), or -1 if the name
     * has no digits. It equals the number that a vendor tool such as
     * CUDA_VISIBLE_DEVICES uses only if hwloc names the devices in the vendor
     * order.
     */
    QV_DEV_ID_ORDINAL
} qv_dev_id_type_t;

/**
 * Version query function.
 *
 * @param[out] major Major version.
 *
 * @param[out] minor Minor version.
 *
 * @param[out] patch Patch version.
 *
 * @retval QV_SUCCESS if the operation completed successfully.
 */
int
qv_version(
    int *major,
    int *minor,
    int *patch
);

/**
 * Returns a string describing the provided return code.
 *
 * @param[in] ec The return code to describe.
 *
 * @retval A pointer to a null-terminated, statically allocated string
 * describing the return code, or an empty string if the code is unrecognized.
 * The caller must not free the returned string.
 */
const char *
qv_err_string(
    int ec
);

/**
 * Creates a scope whose group comprises only the calling process. The group
 * size is 1 and the group rank is 0. This function is not collective.
 *
 * @param[in] iscope The intrinsic scope type used to determine the hardware
 * resources included in the resulting scope. The resources are those of the
 * caller's node.
 *
 * @param[in] flags Flags that influence how the scope is created.
 *
 * @param[out] scope Address of a pointer that will receive the newly created
 * scope. The caller is responsible for freeing this scope with qv_free().
 *
 * @retval QV_SUCCESS if the operation completed successfully.
 * @retval QV_ERR_INVLD_ARG if scope is NULL.
 */
int
qv_process_scope(
    qv_scope_intrinsic_t iscope,
    qv_scope_flags_t flags,
    qv_scope_t **scope
);

/**
 * Creates a subscope of the provided scope spanning a requested number of
 * hardware objects of a given type.
 *
 * This function is not collective. The subscope has the first nobjs hardware
 * objects of the given type in the scope, in the logical order of hwloc. Each
 * caller gets its own subscope. Use qv_split() or qv_split_at() to divide a
 * scope among the tasks of a group.
 *
 * @param[in] scope The parent scope from whose resources the subscope is
 * carved.
 *
 * @param[in] flags Flags that influence how the subscope is created. The
 * library does not use this argument yet.
 *
 * @param[in] type The hardware object type used to size the subscope.
 *
 * @param[in] nobjs The number of hardware objects of the given type to include
 * in the subscope. Must be non-negative.
 *
 * @param[out] subscope Address of a pointer that will receive the newly created
 * subscope. The caller is responsible for freeing this scope with qv_free().
 *
 * @retval QV_SUCCESS if the operation completed successfully.
 * @retval QV_ERR_INVLD_ARG if scope or subscope is NULL, or if nobjs is
 * negative.
 * @retval QV_ERR_HWLOC if the scope has fewer than nobjs objects of the type.
 */
int
qv_create_scope(
    qv_scope_t *scope,
    qv_scope_flags_t flags,
    qv_hw_type_t type,
    int nobjs,
    qv_scope_t **subscope
);

/**
 * Returns the caller's group rank in the provided scope.
 *
 * The rank is node-local. It is a number from 0 to the group size minus 1,
 * and it counts only the tasks on the caller's node. It is not a rank in the
 * whole job.
 *
 * Do not call this function with a subscope from qv_thread_split() or
 * qv_thread_split_at(). The group of a thread scope has no rank.
 *
 * @param[in] scope The scope whose group is queried.
 *
 * @param[out] rank The caller's rank within the scope's group.
 *
 * @retval QV_SUCCESS if the operation completed successfully.
 * @retval QV_ERR_INVLD_ARG if scope or rank is NULL.
 */
int
qv_group_rank(
    qv_scope_t *scope,
    int *rank
);

/**
 * Returns the scope's underlying group's size.
 *
 * The size is node-local. It counts only the tasks of the group on the
 * caller's node. It is not the number of tasks in the whole job. Two tasks on
 * different nodes can get different sizes from the same scope.
 *
 * Do not call this function with a subscope from qv_thread_split() or
 * qv_thread_split_at(). The group of a thread scope has no size.
 *
 * @param[in] scope The scope whose group is queried.
 *
 * @param[out] group_size The number of members in the scope's group on the
 * caller's node.
 *
 * @retval QV_SUCCESS if the operation completed successfully.
 * @retval QV_ERR_INVLD_ARG if scope or group_size is NULL.
 */
int
qv_group_size(
    qv_scope_t *scope,
    int *group_size
);

/**
 * Returns the number of hardware objects contained within the provided scope.
 *
 * The count is for the caller's node only. The function counts an object only
 * if the object lies completely inside the resources of the scope. An object
 * that the scope covers in part is not counted. If the node has no object of
 * the type, the count is 0 and the function succeeds.
 *
 * @param[in] scope The scope whose hardware objects are counted.
 *
 * @param[in] obj The type of hardware object to count.
 *
 * @param[out] nobjs The number of hardware objects of the given type contained
 * within the scope on the caller's node.
 *
 * @retval QV_SUCCESS if the operation completed successfully.
 * @retval QV_ERR_INVLD_ARG if scope or nobjs is NULL.
 */
int
qv_hw_count(
    qv_scope_t *scope,
    qv_hw_type_t obj,
    int *nobjs
);

/**
 * Returns a string identifier for a device in the provided scope.
 *
 * @param[in] scope The scope whose devices are queried.
 *
 * @param[in] dev_obj The device hardware object type to query, such as
 * QV_HW_GPU or QV_HW_NIC.
 *
 * @param[in] dev_index The zero-based index selecting which device of the
 * given type to identify. The index is relative to the scope: index 0 is the
 * first device of the type in the scope, with the devices in the order of
 * their ordinals. It is not the device number of the node. Must be
 * non-negative and less than the number of such devices in the scope (see
 * qv_hw_count()).
 *
 * @param[in] id_type The device identifier format to return, such as
 * QV_DEV_ID_UUID, QV_DEV_ID_PCI_BUS_ID, or QV_DEV_ID_ORDINAL.
 *
 * @param[out] dev_id Address of a pointer that will receive a newly allocated,
 * null-terminated string containing the device identifier. The caller is
 * responsible for freeing this string. The UUID of a device can be an empty
 * string.
 *
 * @retval QV_SUCCESS if the operation completed successfully.
 * @retval QV_ERR_INVLD_ARG if scope or dev_id is NULL, or if dev_index is
 * negative.
 * @retval QV_ERR_NOT_FOUND if dev_index is out of range for the scope.
 */
int
qv_dev_id(
    qv_scope_t *scope,
    qv_hw_type_t dev_obj,
    int dev_index,
    qv_dev_id_type_t id_type,
    char **dev_id
);

/**
 * Synchronizes all members of the provided scope's group.
 *
 * The barrier is collective over the group, so over the tasks on one node. It
 * does not synchronize tasks on other nodes.
 *
 * With an MPI scope, a task that waits in this barrier sleeps and uses almost
 * no CPU time, so the other tasks on the node can use its hardware resources.
 *
 * @param[in] scope The scope whose group participates in the barrier. All
 * members of the group must call this function because it blocks until every
 * member has arrived.
 *
 * @retval QV_SUCCESS if the operation completed successfully.
 * @retval QV_ERR_INVLD_ARG if scope is NULL.
 * @retval QV_ERR_NOT_SUPPORTED if scope is a subscope from qv_thread_split()
 * or qv_thread_split_at().
 */
int
qv_barrier(
    qv_scope_t *scope
);

/**
 * Splits the provided scope into a number of pieces, returning the subscope
 * the caller belongs to.
 *
 * This function is collective over the group of the scope, so over the tasks
 * on one node. Each node splits its own copy of the resources. A color
 * (group_id) has meaning only among the tasks of one node: two tasks on
 * different nodes with the same color get two separate subscopes. The
 * npieces argument is the number of pieces on each node.
 *
 * The colors of the tasks of a node must be of one kind. Either every task
 * passes a non-negative number or QV_SPLIT_UNDEFINED, or every task passes the
 * same automatic QV_SPLIT_* constant. Do not mix the two kinds, and do not mix
 * two automatic constants. If the non-negative colors are not all below
 * npieces, they are renumbered in sorted order. If the tasks of a node use more
 * distinct non-negative colors than npieces, the call fails.
 *
 * @param[in] scope The scope to split.
 *
 * @param[in] npieces The number of pieces to split the scope into, on each
 * node.
 *
 * @param[in] group_id The color selecting which piece the caller joins, or
 * QV_SPLIT_UNDEFINED to opt out of the split (see below), or one of the
 * automatic QV_SPLIT_* grouping constants.
 *
 * @param[out] subscope The resulting subscope the caller belongs to. If the
 * caller provided QV_SPLIT_UNDEFINED, it is excluded from the split and
 * *subscope is set to NULL to signal that no subscope was returned. The caller
 * is responsible for freeing a subscope with qv_free().
 *
 * @retval QV_SUCCESS if the operation completed successfully.
 * @retval QV_ERR_INVLD_ARG if scope or subscope is NULL, if npieces is not
 * positive, or if the colors of the tasks of a node are not of one kind.
 * @retval QV_ERR_SPLIT if the tasks of a node use more distinct colors than
 * npieces.
 */
int
qv_split(
    qv_scope_t *scope,
    int npieces,
    int group_id,
    qv_scope_t **subscope
);

/**
 * Splits the provided scope at the given hardware object type, returning the
 * subscope the caller belongs to.
 *
 * This function is qv_split() with npieces equal to the result of
 * qv_hw_count() for the scope and the type. The count is for the caller's
 * node. Each node splits its own resources, so nodes with different hardware
 * can have different numbers of pieces. All rules for colors in qv_split() also
 * apply here.
 *
 * @param[in] scope The scope to split.
 *
 * @param[in] type The hardware object type to split at.
 *
 * @param[in] group_id The color selecting which piece the caller joins, or
 * QV_SPLIT_UNDEFINED to opt out of the split (see below), or one of the
 * automatic QV_SPLIT_* grouping constants.
 *
 * @param[out] subscope The resulting subscope the caller belongs to. If the
 * caller provided QV_SPLIT_UNDEFINED, it is excluded from the split and
 * *subscope is set to NULL to signal that no subscope was returned. The caller
 * is responsible for freeing a subscope with qv_free().
 *
 * @retval QV_SUCCESS if the operation completed successfully.
 * @retval QV_ERR_INVLD_ARG if scope or subscope is NULL, or if the colors of
 * the tasks of a node are not of one kind.
 * @retval QV_ERR_SPLIT if the tasks of a node use more distinct colors than
 * the node has objects of the type.
 */
int
qv_split_at(
    qv_scope_t *scope,
    qv_hw_type_t type,
    int group_id,
    qv_scope_t **subscope
);

/**
 * Pushes the provided scope's resources onto the binding stack of the scope's
 * group, binding the caller to the scope's resources.
 *
 * The binding applies to the calling thread. This function is not collective.
 *
 * @param[in] scope The scope whose resources the caller is bound to.
 *
 * @retval QV_SUCCESS if the operation completed successfully.
 * @retval QV_ERR_INVLD_ARG if scope is NULL.
 */
int
qv_bind_push(
    qv_scope_t *scope
);

/**
 * Pops the most recent binding off the binding stack of the scope's group,
 * restoring the previous binding established before the corresponding
 * qv_bind_push() call.
 *
 * The first entry on the stack is the binding that the caller had when the
 * scope was created. Do not pop more often than you push.
 *
 * @param[in] scope The scope whose binding is popped.
 *
 * @retval QV_SUCCESS if the operation completed successfully.
 * @retval QV_ERR_INVLD_ARG if scope is NULL.
 * @retval QV_ERR if the stack has only the first entry. The caller's binding
 * does not change, but the stack is then empty and qv_bind_string() fails
 * until the next qv_bind_push().
 */
int
qv_bind_pop(
    qv_scope_t *scope
);

/**
 * Returns a string representation of the caller's current binding within the
 * provided scope.
 *
 * The string describes the binding at the top of the binding stack of the
 * scope's group. It does not describe the resources of the scope. The numbers
 * in the string are for the whole node (see QV_BIND_STRING_LOGICAL and
 * QV_BIND_STRING_PHYSICAL).
 *
 * @param[in] scope The scope in which the caller's binding is queried.
 *
 * @param[in] flags Format flags controlling the representation, such as
 * QV_BIND_STRING_LOGICAL or QV_BIND_STRING_PHYSICAL. Set at least one flag.
 *
 * @param[out] str Address of a pointer that will receive a newly allocated,
 * null-terminated string describing the binding. The caller is responsible for
 * freeing this string.
 *
 * @retval QV_SUCCESS if the operation completed successfully.
 * @retval QV_ERR_INVLD_ARG if scope or str is NULL, or if flags has no
 * format flag set.
 */
int
qv_bind_string(
    qv_scope_t *scope,
    qv_bind_string_flags_t flags,
    char **str
);

/**
 * Releases resources associated with the provided scope.
 *
 * This function is not collective. Passing NULL is a no-op that returns
 * QV_SUCCESS.
 *
 * @param[in] scope The scope to free.
 *
 * @retval QV_SUCCESS if the operation completed successfully.
 */
int
qv_free(
    qv_scope_t *scope
);

#ifdef __cplusplus
}
#endif

#endif

/*
 * vim: ft=cpp ts=4 sts=4 sw=4 expandtab
 */
