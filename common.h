#ifndef COMMON_H
#define COMMON_H

#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <signal.h>
#include <time.h>
#include <errno.h>

/* Named pipes between console and coordinator */
#define JMS_IN  "jms_in"
#define JMS_OUT "jms_out"

/* Limits */
#define MAX_JOBS       1024
#define MAX_POOLS      256
#define MAX_CMD_LEN    4096
#define MAX_PATH_LEN   2048
#define MAX_PIPE_LEN   4096

/* Job status values */
#define STATUS_ACTIVE    0
#define STATUS_FINISHED  1
#define STATUS_SUSPENDED 2

/* Job record, kept by jms_coord */
typedef struct {
    int     job_id;          /* logical job ID (1-based)          */
    pid_t   pid;             /* Linux PID of the job process      */
    int     pool_index;      /* which pool owns this job          */
    int     status;          /* STATUS_ACTIVE / FINISHED / SUSPENDED */
    time_t  start_time;      /* wall-clock time job was submitted */
    char    command[MAX_CMD_LEN]; /* original command string      */
} Job;

/* Pool record, kept by jms_coord */
typedef struct {
    pid_t   pid;                   /* PID of the pool process           */
    int     num_jobs;              /* jobs currently running in pool     */
    int     total_jobs;            /* total jobs ever sent to this pool  */
    int     max_jobs;              /* max jobs this pool can handle      */
    char    pipe_in[MAX_PIPE_LEN]; /* coord → pool pipe name            */
    char    pipe_out[MAX_PIPE_LEN];/* pool → coord pipe name            */
    int     fd_in;                 /* write-end fd (coord writes)        */
    int     fd_out;                /* read-end  fd (coord reads)         */
    int     active;                /* 1 = alive, 0 = exited              */
} Pool;

/* Messages coord ↔ pool  (simple text protocol)
 
  coord → pool:
    SUBMIT <job_id> <command...>\n
    SHUTDOWN\n
 
  pool → coord:
    STARTED  <job_id> <pid>\n
    FINISHED <job_id> <pid> <exit_code>\n
    REPORT   <jobs_finished> <jobs_killed>\n
  */

/* Helper, write a full line to an fd safely */
static inline int write_line(int fd, const char *msg) {
    return write(fd, msg, strlen(msg));
}

#endif
