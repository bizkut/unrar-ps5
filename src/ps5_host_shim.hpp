#ifndef PS5_HOST_SHIM_HPP
#define PS5_HOST_SHIM_HPP
// Host (Linux) test shim: only used with -DPS5_HOST_TEST to run the payload
// logic on a PC. Not part of the PS5 build.
#include <sched.h>
#include <string.h>
typedef cpu_set_t cpuset_t;
#define CPU_LEVEL_WHICH 0
#define CPU_WHICH_PID 0
static inline int cpuset_getaffinity(int,int,long,size_t,cpuset_t *) { return -1; }
static inline int cpuset_setaffinity(int,int,long,size_t,const cpuset_t *) { return -1; }
#endif
