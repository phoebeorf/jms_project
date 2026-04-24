/* jms_coord.c
	
	Job ManagmentSystem : Coordinator
	
	Usage : ./jms_coord -l <path> -n <jobs_pool>

	Responsibilities :
		- Create and manage named pipes(kms_in, jms_out).
		- Accept commands from jms_console.
		- Spawn pool processes dynamically via fork/exec.
		- Handle shutdown gracefully.
	*/

#include "common.h"

// Global state
static Job jobs[MAX_JOBS];
static int job_count = 0;	//sum of total jobs ever submitted
static Pool pools[MAX_POOLS];
static int pool_count = 0;	//sum of total pools ever created
static int jobs_per_pool = 2; //set by -n argument
static char output_path[MAX_PATH_LEN] = ".";	//set by -1 arguments
// fd for the two console pipes
static int fd_jms_in = -1;
static int fd_jms_out = -1;

static void handle_command(const char *line);
static void cmd_submit( const char *command);
static void cmd_status(int job_id);
static void cmd_status_all(int seconds);
static void cmd_show_active(void);
static void cmd_show_pools(void);
static void dmd_show_finished(void);
static void cmd_suspend(int job_id);
static void cmd_resume(int job_id);
static void cmd_shutdown(void);

static int find_or_create_pool(void);
static void create_pool(void);
static void poll_pool_pipes(void);
static void send_to_console(const char *msg);
static Job *find_job(int job_id);

// SIGCHLD handler, reap dead pool/job procs
static void sigchld_handler(int sig){
	(void)sig;
	int status;
	pid_t pid;
	while((pid = waitpid(-1, &status, WNOHANG)) > 0){
		// mark pool as inactive if it was a pool
		for (int i = 0; i <  pool_count; i++){
			if (pools[i].pid == pid){
				pools[i].active = 0;
				break;
			}
		}
	}
}

int main(int argc, char *argv[]){
	// Parse arguments (order not fixed)
	for(int i = 1; i < argc; i++){
		if(strcmp(argv[i], "-l") == 0 && i+1 < argc){
			strncpy(output_path, argv[++i], MAX_PATH_LEN-1);
		}
		else if(strcmp(argv[i], "-n") == 0 && i+1 < argc){
			jobs_per_pool = atoi(argv[++i]);
			if(jobs_per_pool <= 0) jobs_per_pool = 2; 
		}
	}

	// Ensure output directory exists
	mkdir(output_path, 0755);	
	// Install SIGCHLD handler 	
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = sigchld_handler;	
	sa.sa_flags = SA_RESTART ;
	sigaction(SIGCHLD, &sa, NULL);

	// Clean up pipes from previous runs
	unlink(JMS_IN);
	unlink(JMS_OUT);

	// Create named pipes
	if (mkfifo(JMS_IN, 0666) < 0 ) { perror("mkfifo jms_in"); exit(1);}
	if (mkfifo(JMS_OUT, 0666) < 0 ) { perror("mkfifo jms_out"); exit(1);}

	printf("[coord] Started. path=%s, jobs/pool=%d\n", output_path, jobs_per_pool);
	printf("[coord] Waiting for commands on  %s...\n", JMS_IN);
	fflush(stdout);

	// Open jms_out for writting (non-blocking so we don't hang)
	fd_jms_out = open(JMS_OUT, O_WRONLY);
	// May fail until console opens the read end, retry in loop

	// main event loop
	char buf[MAX_CMD_LEN];
	while(1){
		// (re)open jms_in for reading (blocking until console opens it)
		fd_jms_in = open(JMS_IN, O_RDONLY);
		if (fd_jms_in < 0) {perror("open jms_in"); sleep(1); continue;}
		// (re)open jms_out if notyet open
		if (fd_jms_out < 0)
			fd_jms_out = open(JMS_OUT, O_WRONLY);
			
		// read one ccommand line
		ssize_t n = read(fd_jms_in,buf, sizeof(buf)-1);
		close(fd_jms_in); 
		fd_jms_in = -1;

		if (n <=  0){
			//also service pool pipes while idle
			poll_pool_pipes();
			continue;			
		}
		buf[n] = '\0';

		char *nl = strchr(buf, '\n');
		if (nl) *nl = '\0'; //strip newline
		
		if(strlen(buf) == 0){ poll_pool_pipes(); continue;} //ignore empty lines, but still service pool pipes

		// reopen jms_out , console should be listening now
		if (fd_jms_out < 0)
			fd_jms_out = open(JMS_OUT, O_WRONLY);

		poll_pool_pipes();
		handle_command(buf);

		if (fd_jms_out >= 0){
			close(fd_jms_out);
			fd_jms_out = -1;
		}
	}
	return 0;
}

// Send a message to the console, write a response line
static void send_to_console(const char *msg){
	if (fd_jms_out < 0){
		fd_jms_out = open(JMS_OUT, O_WRONLY);
	}
	if (fd_jms_out >= 0){
		write(fd_jms_out, msg, strlen(msg));
		write(fd_jms_out, "\n", 1);
	}
}

/* poll_pool_pipes: read any pending messages 
	from pool to coord pipes (non-blocking) */

static void poll_pool_pipes(void){
	char buf[MAX_CMD_LEN];
	for (int i = 0; i < pool_count; i++){
		if (!pools[i].active && pools[i].fd_out < 0) continue; //skip dead pools
		//try non-blocking read
		int flags = fcntl(pools[i].fd_out, F_GETFL, 0);
		fcntl(pools[i].fd_out, F_SETFL, flags | O_NONBLOCK);

		ssize_t n = read(pools[i].fd_out, buf, sizeof(buf)-1);
		if (n <= 0) continue; //no data or error, skip
		buf[n] = '\0';

		//parse pool mmessages line by line
		char *line = strtok(buf, "\n");
		while(line){
			int job_id; pid_t pid; int exit_code;

			if (sscanf(line, "STARTED %d %d", &job_id, &pid) == 2){
				Job *job = find_job(job_id);
				if (job){
					job->pid = pid;
					job->status = STATUS_ACTIVE;
				}
			}
			else if (sscanf(line, "FINISHED %d %d %d", &job_id, (int*)&pid, &exit_code) == 3){
				Job *j = find_job(job_id);
				if (j){
					j->status = STATUS_FINISHED;
					pools[i].num_jobs--;
				}
			}
			else if (strncmp(line, "REPORT", 6) == 0){
				//pool  is  about to  exit
				pools[i].active = 0;
			}
			line = strtok(NULL, "\n");
		}
	}
}

// Find a job by ID, return NULL if not found
static Job *find_job(int job_id){
	for (int i = 0; i < job_count; i++){
		if (jobs[i].job_id == job_id){
			return &jobs[i];
		}
	}
	return NULL;
}	

// handle_command: dispatch incomming  line
static void handle_command(const char *line){
	char cmd[64];
	char rest[MAX_CMD_LEN] = "";

	sscanf(line, "%63s", cmd);
	const char *p = line + strlen(cmd);
	while (*p == ' ') p++; //skip spaces
	strncpy(rest, p, MAX_CMD_LEN-1);

	if(strcmp(cmd, "submit") == 0){
		cmd_submit(rest);
	}
	else if(strcmp(cmd, "status-all") == 0){
		// could be "status 3" or "status all" or "statusn all 60"
		// already split on first space so cmd="STATUS" and rest="3""
		int job_id = atoi(rest);
		cmd_status(job_id);
	}
	else if(strcmp(cmd, "status-all") == 0){
		int seconds = 0;
		if(strlen(rest) > 0){
			seconds = atoi(rest);
		}
		cmd_status_all(seconds);
	}
	else if(strcmp(cmd, "show-active") == 0){
		cmd_show_active();
	}
	else if(strcmp(cmd, "show-pools") == 0){
		cmd_show_pools();
	}
	else if(strcmp(cmd, "show-finished") == 0){
		dmd_show_finished();
	}
	else if(strcmp(cmd, "suspend") == 0){
		cmd_suspend(atoi(rest));
	}
	else if(strcmp(cmd, "resume") == 0){
		cmd_resume(atoi(rest));
	}
	else if(strcmp(cmd, "shutdown") == 0){
		cmd_shutdown();
	}
	else{
		char resp[128];
		snprintf(resp, sizeof(resp), "ERROR Unknown command: %s", cmd);
		send_to_console(resp);	
	}
}

// Returns index of a pool that can accept a new job, or -1 if none available
static int find_or_create_pool(void){
	// Find an active pool with capacity
	for (int i = 0; i < pool_count; i++){
		if (pools[i].active && pools[i].num_jobs < pools[i].max_jobs){
			return i;
		}
	}
	// No available pool, try to create a new one if we have capacity
	if (pool_count < MAX_POOLS){
		create_pool();
		return pool_count - 1; //new pool is last in array
	}
	return -1; //no pool available
}	

// create_pool: fork a new pool process
static void create_pool(void){
	int idx = pool_count;
	if(idx >= MAX_POOLS){fprintf(stderr, "Too many pools\n"); return;} //sanity check

	//pipe names
	snprintf(pools[idx].pipe_in, MAX_PIPE_LEN, "%s/pool_%d_in", output_path, idx);
	snprintf(pools[idx].pipe_out, MAX_PIPE_LEN, "%s/pool_%d_out", output_path, idx);

	unlink(pools[idx].pipe_in);
	unlink(pools[idx].pipe_out);
	mkfifo(pools[idx].pipe_in, 0666);
	mkfifo(pools[idx].pipe_out, 0666);

	pools[idx].max_jobs = jobs_per_pool;
	pools[idx].num_jobs = 0;
	pools[idx].total_jobs = 0;
	pools[idx].active = 1;
	pools[idx].fd_in = -1;
	pools[idx].fd_out = -1;

	pid_t pid = fork();
	if (pid < 0){
		perror("fork");
		return;		
	}
	if(pid ==0){
		//child:exec jms_pool
		char idx_str[16],max_str[16];
		snprintf(idx_str, sizeof(idx_str), "%d", idx);
		snprintf(max_str, sizeof(max_str), "%d", jobs_per_pool);
		execl("./jms_pool", "jms_pool", 
			"-i", pools[idx].pipe_in,
			"-o", pools[idx].pipe_out,
			"-n", max_str,
			"-l", output_path,
			"-p", idx_str, 
			NULL);
		perror("execl jms_pool");
		exit(1);
	}
	//parent: record pool
	pools[idx].pid = pid;
	pool_count++;

	//open write end to pool (coord to pool)
	pools[idx].fd_in = open(pools[idx].pipe_in, O_WRONLY);
	//open read end from pool (pool to coord)
	pools[idx].fd_out = open(pools[idx].pipe_out, O_RDONLY | O_NONBLOCK);

	printf("[coord] Created pool %d (pid=%d)\n", idx, pid);
	fflush(stdout);

}	

static void cmd_submit(const char *command){
	if (strlen(command) == 0){
		send_to_console("ERROR : No command given");
		return;
	}

	int idx = find_or_create_pool();

	//assign job ID
	int job_id = job_count + 1; 
	jobs[job_count].job_id = job_id;
	jobs[job_count].pid = -1; //not started yet		
	jobs[job_count].pool_index = idx;
	jobs[job_count].status = STATUS_ACTIVE;
	jobs[job_count].start_time = time(NULL);
	strncpy(jobs[job_count].command, command, MAX_CMD_LEN-1);
	job_count++;

	pools[idx].num_jobs++;
	pools[idx].total_jobs++;

	//send SUBMIT message to pool
	char msg[MAX_CMD_LEN+64];
	snprintf(msg, sizeof(msg), "SUBMIT %d %s", job_id, command);
	write(pools[idx].fd_in, msg, strlen(msg));

	//wait briefly for pool to report the PID back
	usleep(100000); //100ms
	poll_pool_pipes();

	char resp[128];
	snprintf(resp, sizeof(resp), "JobID: %d, PID: %d", job_id, jobs[job_count - 1].pid);
	send_to_console(resp);
}

static void cmd_status(int job_id){
	poll_pool_pipes();
	Job *job = find_job(job_id);
	char resp[256];

	if (!job){
        snprintf(resp, sizeof(resp), "JobID %d: not found", job_id);
    } else if (job->status == STATUS_ACTIVE) {
        time_t elapsed = time(NULL) - job->start_time;
        snprintf(resp, sizeof(resp),"JobID %d Status: Active (running for %ld seconds)",job_id, (long)elapsed);
    } else if (job->status == STATUS_FINISHED) {
        snprintf(resp, sizeof(resp), "JobID %d Status: Finished", job_id);
    } else {
        snprintf(resp, sizeof(resp), "JobID %d Status: Suspended", job_id);
    }
	send_to_console(resp);
}

static void cmd_status_all(int seconds){
	poll_pool_pipes();
	char resp[MAX_CMD_LEN*4]="";	
	time_t now = time(NULL);

	for (int i = 0; i < job_count; i++){
        //lter by time window if seconds > 0
        if (seconds > 0 && (now - jobs[i].start_time) > seconds) continue;

        char line[256];
        if (jobs[i].status == STATUS_ACTIVE) {
            long elapsed = (long)(now - jobs[i].start_time);
            snprintf(line, sizeof(line),
                     "JobID %d Status: Active (running for %ld sec)\n",
                     jobs[i].job_id, elapsed);
        } else if (jobs[i].status == STATUS_FINISHED) {
            snprintf(line, sizeof(line),
                     "JobID %d Status: Finished\n", jobs[i].job_id);
        } else {
            snprintf(line, sizeof(line),
                     "JobID %d Status: Suspended\n", jobs[i].job_id);
        }
        strncat(resp, line, sizeof(resp) - strlen(resp) - 1);
    }

    if (strlen(resp) == 0) strncat(resp, "No jobs found\n", sizeof(resp) - 1);
    send_to_console(resp);

}

static void cmd_show_active(void){
	poll_pool_pipes();
	char resp[MAX_CMD_LEN*4]="Active Jobs:\n";

	int found = 0;
	for (int i = 0; i < job_count; i++){
		if (jobs[i].status == STATUS_ACTIVE){
			char line[64];
			snprintf(line, sizeof(line), "JobID %d\n",jobs[i].job_id);
			strncat(resp, line, sizeof(resp) - strlen(resp) - 1);
			found++;
		}
	}
	if (!found) strncat(resp, "None\n", sizeof(resp) - strlen(resp) - 1);
	send_to_console(resp);
}

static void cmd_show_pools(void){
	poll_pool_pipes();
	char resp[MAX_CMD_LEN*4]="Pool & NumOfJobs:\n";	

	int found = 0;
	for (int i = 0; i < pool_count; i++){
		if (pools[i].active){
			char line[64];
			snprintf(line, sizeof(line), "%d %d \n",
				pools[i].pid, pools[i].num_jobs);
			strncat(resp, line, sizeof(resp) - strlen(resp) - 1);
			found++;
		}
	}
	if (!found) strncat(resp, "No active pools\n", sizeof(resp) - strlen(resp) - 1);
	send_to_console(resp);
}

static void dmd_show_finished(void){
	poll_pool_pipes();
	char resp[MAX_CMD_LEN*4]="Finished Jobs:\n";	

	int found = 0;
	for (int i = 0; i < job_count; i++){
		if (jobs[i].status == STATUS_FINISHED){
			char line[64];
			snprintf(line, sizeof(line), "JobID %d\n",jobs[i].job_id);
			strncat(resp, line, sizeof(resp) - strlen(resp) - 1);
			found++;
		}
	}
	if (!found) strncat(resp, "None\n", sizeof(resp) - strlen(resp) - 1);
	send_to_console(resp);
}

static void cmd_suspend(int job_id){
	Job *job = find_job(job_id);
	char resp[128];

	if (!job || job->pid <= 0){
		snprintf(resp, sizeof(resp), "JobID %d : not found or not running", job_id);
	}
	else{
		kill(job->pid, SIGSTOP);
		job->status = STATUS_SUSPENDED;
		snprintf(resp, sizeof(resp), "JobID %d suspended", job_id);
	}
	send_to_console(resp);
}

static void cmd_resume(int job_id){
	Job *job = find_job(job_id);
	char resp[128];

	if (!job || job->pid <= 0){
		snprintf(resp, sizeof(resp), "JobID %d : not found or not running", job_id);
	}
	else{
		kill(job->pid, SIGCONT);
		job->status = STATUS_ACTIVE;
		snprintf(resp, sizeof(resp), "JobID %d resumed", job_id);
	}
	send_to_console(resp);
}

static void cmd_shutdown(void){
	int still_running = 0;
	
	//count active jobs
	for (int i = 0; i < job_count; i++){
		if (jobs[i].status == STATUS_ACTIVE){
			still_running++;
		}
	}
	//send SIGTERM to all active pools
	for (int i = 0; i < pool_count; i++){
		if (pools[i].active){
			//tell pool to shutdown via pipe first
			write_line(pools[i].fd_in, "SHUTDOWN\n");
		}
	}

	//wait for pool to finish
	for(int i = 0; i < pool_count; i++){
		if (pools[i].active){
			waitpid(pools[i].pid, NULL, 0);
			pools[i].active = 0;
		}
	}

	//sent summary to console
	char resp[256];	
	snprintf(resp, sizeof(resp), "Served %d jobs, %d are still running.", job_count, still_running);

	send_to_console("resp");

	//cleanup pipes
	unlink(JMS_IN);
	unlink(JMS_OUT);

	printf("[coord] Shutdown complete.\n");
	exit(0);
}	