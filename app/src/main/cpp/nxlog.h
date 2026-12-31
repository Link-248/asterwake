#pragma once

// One log per game process. The startup worker opens it before starting the host.
int nxlog_open(const char *path);
int nxlog_opened(void);
