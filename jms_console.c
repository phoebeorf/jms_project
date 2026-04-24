/* jms_console.c 

	Job ManagmentSystem : Console (user interface)
	
	Usage : ./jms_console -w <jms_in> -r <jms_out> -o <operations_file>

	Responsibilities :
		- Read commands from file or stdin.
		- Send each command to jms_coord via jms_in pipe.
		- Read and print the response from jms_out pipe.
*/

#include "common.h"

/*send_command : writes one ccommand to jms_in, then reads and 
	prints the response from jms_out */
static void send_command(const char *jms_in, const char *jms_out, const char *command){
	//write command to jms_in
	int fd_out = open(jms_out, O_RDONLY | O_NONBLOCK);
	if (fd_out < 0){ perror("open jms_out"); return;}	

	//write command to jms_in
	int fd_in = open(jms_in, O_WRONLY);
	if (fd_in < 0){ perror("open jms_in"); close(fd_out); return;}	
	write(fd_in, command, strlen(command));
	write(fd_in, "\n", 1);
	close(fd_in);

	int flags = fcntl(fd_out, F_GETFL, 0);
	fcntl(fd_out, F_SETFL, flags & ~O_NONBLOCK);

	char buf[MAX_CMD_LEN*4];
	ssize_t n = read(fd_out, buf, sizeof(buf)-1);
	close(fd_out);
	if (n > 0){
		buf[n] = '\0';
		printf("%s\n", buf);
		//ensure output ends with newline
		if (buf[n-1] != '\n') printf("\n");
	}
}

//main function
int main(int argc, char *argv[]){

	char jms_in[MAX_PIPE_LEN] = JMS_IN; //default : "jms_in"
	char jms_out[MAX_PIPE_LEN] = JMS_OUT; //default : "jms_out"
	char operations_file[MAX_PATH_LEN] = "";	

	//parse arguments, order not fixed
	for (int i = 1; i < argc; i++){
		if (strcmp(argv[i], "-w") == 0 && i+1 < argc){
			strncpy(jms_in, argv[++i], MAX_PIPE_LEN-1);
		} else if (strcmp(argv[i], "-r") == 0 && i+1 < argc){
			strncpy(jms_out, argv[++i], MAX_PIPE_LEN-1);
		} else if (strcmp(argv[i], "-o") == 0 && i+1 < argc){
			strncpy(operations_file, argv[++i], MAX_PATH_LEN-1);
		}	
}
	FILE *input = NULL;

	//open operations file if given, otherwise use stdin
	if (strlen(operations_file) > 0){
		input = fopen(operations_file, "r");
		if (!input){
			fprintf(stderr, "Console : cannot open operations file %s\n", operations_file);
			//fall back to stdin
		}
	}
	//if no file ore file missing, use stdin
	if (!input){
		input = stdin;
		printf("jms>");
		fflush(stdout);
	}

	//main loop ,read commands line by line
	char line[MAX_CMD_LEN];
	while(fgets(line, sizeof(line), input)){
		//strip newline
		char *nl = strchr(line, '\n');
		if (nl) *nl = '\0';	
		//skip empty lines and comments
		if (strlen(line) == 0 || line[0] == '#') {
			if (input == stdin) {
				printf("jms>");
				fflush(stdout);		
			}
			continue;
		}
		//send command to coord and print response
		send_command(jms_in, jms_out, line);
		//if shutdown was sent, we are done
		if (strcmp(line, "shutdown") == 0){
			break;
		}
		if (input == stdin) {
			printf("jms>");
			fflush(stdout);		
		}
	}
	if (input != stdin){
		fclose(input);
	}
	return 0;
}