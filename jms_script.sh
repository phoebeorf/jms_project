#!/bin/bash
# jms_script.sh : Statistics script for jms job output directories

# parse arguments (order not fixed)
PATH_ARG=""
COMMAND=""
COMMAND_ARG=""

while [[ $# -gt 0 ]]; do
	case "$1" in
		-l)
			PATH_ARG="$2"
			shift 2
			;;
		-c)
			COMMAND="$2"
			shift 2
			;;
		*)
			shift 
			;;
	esac
done

#validate 
if [[ -z "$PATH_ARG" ]]; then
	echo "Usage : $0 -l <path> [-c <command>]"
	exit 1
fi

if [[ ! -d "$PATH_ARG" ]]; then
	echo "Error : Directory '$PATH_ARG' does not exist"
	exit 1
fi

#final all job output directories
#they muatch the partern : outputs_<jobid>_<pid>_<date>_<tame>
JOB_DIRS=$(find "$PATH_ARG" -maxdepth 1 -type d -name "outputs_*" 2>/dev/null)

#execute command
case "$COMMAND" in
	list)
		#list all job directories
		if [[ -z "$JOB_DIRS" ]]; then
			echo "No job output directories found."
		else
			echo "$JOB_DIRS"
		fi
		;;
	size*)
        # size [n] - list directories sorted by ascending size
        # optionally show only top n largest
        N=$(echo "$COMMAND" | awk '{print $2}')

        if [[ -z "$JOB_DIRS" ]]; then
            echo "No job directories found."
            exit 0
        fi

        # compute sizes and sort ascending
        SORTED=$(du -s $JOB_DIRS 2>/dev/null | sort -n)

        if [[ -n "$N" && "$N" =~ ^[0-9]+$ ]]; then
            # show only the n largest (tail)
            echo "$SORTED" | tail -n "$N"
        else
            echo "$SORTED"
        fi
        ;;

    purge)
        # delete all job output directories
        if [[ -z "$JOB_DIRS" ]]; then
            echo "No job directories to purge."
        else
            echo "$JOB_DIRS" | xargs rm -rf
            echo "Purged all job directories."
        fi
        ;;

    *)
        echo "Unknown command: $COMMAND"
        echo "Available commands: list | size [n] | purge"
        exit 1
        ;;
esac

exit 0