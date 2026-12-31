// The front end's error dialog for t_err: in its own file, so it replaces hle_err.c's weak default at link time as a front end's does
int t_err_front(const char *title, const char *text);
int front_message(const char *title, const char *text) { return t_err_front(title, text); }
