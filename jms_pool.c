/* jms_pool.c
	
	Job ManagmentSystem : Pool Process
	
	Usage(called by jms_coord via execl) : 
		./jms_pool -i <pipe_in> -o <pipe_out> -n <max_jobs> -l <path> -p <pool_idx>

	Responsibilities :
		- Read SUMBIT commands from coordiator via pipe_in.
		- Fork a child process for each job.
		- Redirect job stdout/stderr to ouyput files.
		- Report STARTED/FINISHED back to coordinator via pipe_out.
		- Handle SHUTDOWN gracefully.
	*/

#include "common.h"

// Pool local job tracking
typedef struct {
	int job_id;
	pid_t pid;
	int activate;
} PoolJob;	

static PoolJob pool_jobs[MAX_JOBS];
static int pool_job_count = 0;	

// Arguments
static char pipe_in[MAX_PIPE_LEN] = "";
static char pipe_out[MAX_PIPE_LEN] = "";
static int max_jobs = 2;
static char output_path[MAX_PATH_LEN] = "";
static int pool_idx = 0;

// File descriptors 
static int fd_in = -1; //for reading commands from coordinator
static int fd_out = -1; //for writing status back to coordinator

// How many jobs finished so far
static int finished_jobs = 0;
static int jobs_killed = 0;

// Forward declarations
static void run_job(int job_id, const char *command);
static void report_to_coord(const char *msg);
static void sigchld_handler(int sig);
__attribute__((unused)) static void sigterm_handler(int sig);

int main(int argc, char *argv[]){
	//parse arguments
	for(int i = 1; i < argc; i++){
		if (strcmp(argv[i], "-i") == 0 && i+1 < argc){
			strncpy(pipe_in, argv[++i], MAX_PIPE_LEN-1);
		} else if (strcmp(argv[i], "-o") == 0 && i+1 < argc){
			strncpy(pipe_out, argv[++i], MAX_PIPE_LEN-1);
		} else if (strcmp(argv[i], "-n") == 0 && i+1 < argc){
			max_jobs = atoi(argv[++i]);
		} else if (strcmp(argv[i], "-l") == 0 && i+1 < argc){
			strncpy(output_path, argv[++i], MAX_PATH_LEN-1);
		} else if (strcmp(argv[i], "-p") == 0 && i+1 < argc){
			pool_idx = atoi(argv[++i]);
		}
	}

	//install signal handlers
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));

	sa.sa_handler = sigchld_handler;
	sa.sa_flags = SA_RESTART;
	sigaction(SIGCHLD, &sa, NULL);

	//open pipes
	//open read end from coord (blocks until coord opens write end)
	fd_in = open(pipe_in, O_RDONLY);
	if (fd_in < 0){ perror("open pipe_in"); exit(1);}

	//open write end to coord (blocks until coord opens read end)
	fd_out = open(pipe_out, O_WRONLY);
	if (fd_out < 0){ perror("open pipe_out"); exit(1);}

	printf("[pool %d] Ready. max_jobs=%d\n", pool_idx, max_jobs);
	fflush(stdout);

	// Main read loop
	char buf[MAX_CMD_LEN];
	while(1){
		ssize_t n = read(fd_in, buf, sizeof(buf)-1);
		if (n <= 0) continue; //no data or error
		buf[n] = '\0';

		//process all lines in the buffer
		char *line = strtok(buf, "\n");
		while(line){
			if(strncmp(line, "SHUTDOWN", 8) == 0){
				//graceful shutdown, sent SIGTERM to all active jobs
				for (int i = 0; i < pool_job_count; i++){
					if (pool_jobs[i].activate){
						kill(pool_jobs[i].pid, SIGTERM);
						jobs_killed++;
					}
				}
				//wait for all children
				while(wait(NULL) > 0);

				//report back to coordinator
				char msg[128];
				snprintf(msg, sizeof(msg), "REPORT %d finished, %d killed", finished_jobs, jobs_killed);
				report_to_coord(msg);

				close(fd_in);
				close(fd_out);

				printf("[pool %d] Shutdown. finished=%d killed=%d\n", pool_idx, finished_jobs, jobs_killed);
				exit(0);
			}
			else{
				// SUBMIT <job_id> <command>
				int job_id;
				char command[MAX_CMD_LEN] = "";

				if (sscanf(line, "SUBMIT %d %[^\n]", &job_id, command) >= 1){
					run_job(job_id, command);
				}
			}
			line = strtok(NULL, "\n");
		}
	}
	//pipe broken, exit cleanly
	close(fd_in);
	close(fd_out);	
	exit(0);
}

//run_job : fork a child to execute the command
static void run_job(int job_id, const char *command){
	/* Built output directory name.
		Fotmat : output_jobid_pid_date_time
		We use the pool's PID as a placeholder, the child will use its own PID.
		We create the directory AFTER fork so we have the real child pid. */
	pid_t pid = fork();
	if (pid < 0){
		perror("pool : fork job");
		return;
	}
	if (pid == 0){
		// CHILD : run the actual job 

		//build directory name with real child PID
		time_t now = time(NULL);
		struct tm *tm_info = localtime(&now);
		char date_str[16], time_str[16];
		strftime(date_str, sizeof(date_str), "%Y%m%d", tm_info);
		strftime(time_str, sizeof(time_str), "%H%M%S", tm_info);

		char dir[8192];
		snprintf(dir, sizeof(dir), "%s/outputs_%d_%d_%s_%s", output_path, job_id, (int)getpid(), date_str, time_str);

		mkdir(dir, 0755);

		//build stdout/stderr file paths
		char stdout_file[8192], stderr_file[8192];
		snprintf(stdout_file, sizeof(stdout_file), "%s/stdout_%d", dir, job_id	);
		snprintf(stderr_file, sizeof(stderr_file), "%s/stderr_%d", dir, job_id);

		//redirect stdout
		int fd_stdout = open(stdout_file, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (fd_stdout >= 0){
			dup2(fd_stdout, STDOUT_FILENO);
			close(fd_stdout);
		} 

		//redirect stderr
		int fd_stderr = open(stderr_file, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (fd_stderr >= 0){
			dup2(fd_stderr, STDERR_FILENO);
			close(fd_stderr);
		}

		//close pipe fds, child doesn't need them
		close(fd_in);
		close(fd_out);

		//tokenise command into argv
		char cmd_copy[MAX_CMD_LEN];
		strncpy(cmd_copy, command, MAX_CMD_LEN-1);

		char *args[128];
		int argc = 0;
		char *token = strtok(cmd_copy, " ");
		while(token && argc < 127){
			args[argc++] = token;
			token = strtok(NULL, " ");
		}
		args[argc] = NULL;

		execvp(args[0], args);
		//if execvp fails
		perror("pool : execvp");
		exit(127);
	}
	// PARENT(pool) : record the job
	char msg[128];
	snprintf(msg, sizeof(msg), "STARTED %d %d\n", job_id, (int)pid);
	report_to_coord(msg);

	printf("[pool %d] Started job %d pid=%d cmd=%s\n", pool_idx, job_id, (int)pid, command);
	fflush(stdout);
}

//report_to_coord : write a line to coord pipe
static void report_to_coord(const char *msg){
	if(fd_out >= 0){
		write(fd_out, msg, strlen(msg));
	}
}

//sigchld_handler : reap finished child jobs
static void sigchld_handler(int sig){
	(void)sig;
	int status;
	pid_t pid;

	while((pid = waitpid(-1, &status, WNOHANG)) > 0){
		int exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
		//find which job this was
		for (int i = 0; i < pool_job_count; i++){
			if (pool_jobs[i].pid == pid && pool_jobs[i].activate){
				pool_jobs[i].activate = 0;
				finished_jobs++;
				//report finished coordinator
				char msg[128];
				snprintf(msg, sizeof(msg), "FINISHED %d %d %d\n", pool_jobs[i].job_id, (int)pid, exit_code);
				report_to_coord(msg);
				printf("[pool %d] Finished job %d pid=%d exit=%d\n", pool_idx, pool_jobs[i].job_id, (int)pid, exit_code);
				fflush(stdout);
				break;
			}
		}
	}
}

//sigterm_handler : coordinator sent SIGTERM (alternative shutdown path)
__attribute__((unused)) static void sigterm_handler(int sig){
	(void)sig;
	//kill all active jobs
	for (int i = 0; i < pool_job_count; i++){
		if (pool_jobs[i].activate){
			kill(pool_jobs[i].pid, SIGTERM);
			jobs_killed++;
		}
	}
	//wait for all children	
	while(wait(NULL) > 0);

	//report back to coordinator
	char msg[128];
	snprintf(msg, sizeof(msg), "REPORT %d finished, %d killed", finished_jobs, jobs_killed);
	report_to_coord(msg);

	close(fd_in);
	close(fd_out);		
	exit(0);	
}
