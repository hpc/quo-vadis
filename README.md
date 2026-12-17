[![QA](https://github.com/hpc/quo-vadis/actions/workflows/qa.yml/badge.svg)
](https://github.com/hpc/quo-vadis/actions/workflows/qa.yml)

# quo-vadis

**This project is under active development and is currently not stable.**

A next-generation, machine-independent coordination layer to arbitrate access
among multiple runtime components and map tasks efficiently to heterogeneous
architectures.

## Building
```shell
mkdir build && cd build && cmake .. && make
```
Or, using [ninja](https://ninja-build.org/), perform the following:
```shell
mkdir build && cd build && cmake -G Ninja .. && ninja
```

### Build Options
Below is a table of build options for quo-vadis (QV). Options can be specified
in a variety of ways using `cmake` or `ccmake`. For example,
```shell
cmake -DQV_GPU_SUPPORT=OFF -DQV_FORTRAN_SUPPORT=OFF ..
```

| Option                       | Default | Comment                             |
| ---------------------------- | ------- | ----------------------------------- |
| QV_FORTRAN_SUPPORT           | ON      | Toggle Fortran support              |
| QV_GPU_SUPPORT               | ON      | Toggle GPU support                  |
| QV_MPI_SUPPORT               | ON      | Toggle MPI support                  |
| QV_OMP_SUPPORT               | ON      | Toggle OpenMP support               |


### Developer Build Options
Below is a table of build options for quo-vadis developers. Options can be
specified in a variety of ways using `cmake` or `ccmake`. For example,
```shell
cmake -DQV_SANITIZE=address ..
```

| Option              | Default | Comment                                      |
| ------------------- | ------- | -------------------------------------------- |
| QV_SANITIZE         | none    | Available: address;thread;undefined          |
| QV_COVERAGE         | OFF     | Enable gcov code coverage instrumentation    |
| QV_DEVELOPER_MODE   | depends | If in repo, ON by default; OFF otherwise     |

## Developer Documentation
See [Git Workflow](docs/git-workflow.md) for our typical branching, pull
request, and rebasing conventions.

## Testing
```shell
ctest
# Or target a specific suite of tests
ctest -L core
# Or verbosely
ctest -V
```

## Code Coverage
Coverage reports are generated with [gcovr](https://gcovr.com), so install it
first (e.g, `pip install gcovr`).

Configure with coverage instrumentation enabled. This forces an unoptimized,
debuggable build so that line-level coverage maps accurately back to the
source:
```shell
cmake -DQV_COVERAGE=ON ..
make
```
Then run the test suite and generate a report. The `coverage` target runs
`ctest` and writes an HTML report plus a Cobertura XML file under
`build/coverage/`:
```shell
make coverage
# Or, using ninja:
ninja coverage
```
Open `build/coverage/index.html` to view the results.

The `coverage` target is only registered when `gcovr` is found at configure
time. If `gcovr` is not installed, the build is still instrumented and the
resulting `.gcda`/`.gcno` files can be processed manually with `gcov`.

## Benchmarking
A micro-benchmark suite under `tests/benchmarks/` measures the average (plus
min/max) execution time of the public functions exposed by `quo-vadis.h`,
`quo-vadis-thread.h`, and `quo-vadis-mpi.h`. Functions that operate on a
`qv_scope_t` are benchmarked by a shared driver, so the process, thread, and
MPI suites reuse the same measurement and reporting code.

The benchmarks are registered with `ctest` under the `benchmark` label and run
against a `quo-vadisd` daemon (started automatically, just like the tests):
```shell
# Run all benchmarks.
ctest -L benchmark -V
# Or a single scope kind (process, thread, or mpi).
ctest -R bench-process -V
ctest -R bench-thread -V
ctest -R bench-mpi -V
```
The benchmark binaries (`qvb-process`, `qvb-thread`, `qvb-mpi`) can also be run
directly once a daemon is available; the MPI benchmark is launched with
`mpiexec` and only rank 0 prints results:
```shell
# Launch the daemon (see Examples below), then:
./build/tests/benchmarks/qvb-process
mpiexec -n 2 ./build/tests/benchmarks/qvb-mpi
```

The number of timed iterations per function defaults to 10 and can be
overridden with the `QVB_ITERS` environment variable:
```shell
QVB_ITERS=1000 ctest -R bench-process -V
```

The barrier benchmark (`qvb-barrier`) measures `qv_barrier` on an MPI scope:
latency, wake latency when one rank arrives late, the CPU time that waiting
ranks use, and the slowdown that waiting ranks cause to a busy rank on the same
CPU. Run it with at least two ranks, all on one node:
```shell
mpiexec -n 6 ./build/tests/benchmarks/qvb-barrier
```
Two more environment variables select what it runs. `QVB_BARRIER_TESTS` is a
comma-separated list of `latency`, `wake`, `setup`, `noise`, and
`interference` (default: all). `QVB_BARRIER_WAKE_MS` is a comma-separated list
of the delays in milliseconds for the wake test (default: `1,5,50`).
```shell
QVB_BARRIER_TESTS=latency,wake QVB_BARRIER_WAKE_MS=1,20 \
    mpiexec -n 6 ./build/tests/benchmarks/qvb-barrier
```

Only performance numbers from `Release` builds should be cited. In-repo builds
default to `Debug` with developer flags enabled, which are not representative of
real-world performance; configure a `Release` build before collecting numbers to
report:
```shell
cmake -DCMAKE_BUILD_TYPE=Release ..
```

## Environment Variables
```shell
QV_PORT # The port number used for client/server communication.
QV_DISCOVERY_TIMEOUT # Seconds a client waits to find a running daemon (default 5).
                     # A value <= 0 waits forever (use with care).
QV_RPC_TIMEOUT # Seconds a client waits for each daemon reply (default 20).
               # A value <= 0 waits forever (use with care).
QV_TMPDIR # Directory used for temporary files.
QV_VEXCEPT # When set to any value provides verbose exception output.
QV_VMAP # When set to any value provides verbose mapping output.
```

For developers and debugging:
```shell
HWLOC_XMLFILE # Path to system topology XML file.
```
### Examples
```shell
# Launch the daemon with specified port.
build/src/quo-vadisd --port 55996
# Run a test.
./build/tests/test-process-scopes
```

QV supports both manual and automatic `quo-vadisd` startup for MPI applications.
For this to work, the path to `quo-vadisd` must be in your `PATH`.
```shell
# Set PATH to location of quo-vadisd. For installs
# this will commonly be set to CMAKE_INSTALL_PREFIX/bin.
PATH=$PWD/build/src:$PATH
# Optionally set the communication port via environment variable.
# If QV_PORT is not set, then QV will chose a default port for you.
# Run a test.
mpiexec -n 2 build/tests/test-mpi-scopes
```

## Internal Software Dependencies
* hwloc (https://github.com/open-mpi/hwloc)
* cereal (https://github.com/USCiLab/cereal)
* spdlog (https://github.com/gabime/spdlog)

## External Software Dependencies
* Required
    * ZeroMQ (https://github.com/zeromq/libzmq)
* Optional
    * An MPI-3 implementation (https://www.open-mpi.org, https://www.mpich.org)

## Packaging for Developers
```shell
# To generate source distributions, run the following:
git branch -m roll-release
git clone $PWD release
mkdir release/build
cd release/build
cmake ..
# Or  cmake -DQV_VERSION_SUFFIX=rc1 ..
cpack --config CPackSourceConfig.cmake
```

## Los Alamos National Laboratory Code Release
LA-CC-21-084
