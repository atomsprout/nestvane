#!/system/bin/sh
# am, as Android has it: the activity manager's shell commands. (Android's own also starts
# instrumentation through app_process, which the shell command does as well.)
exec cmd activity "$@"
