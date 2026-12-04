#pragma once
#include <windows.h>

BOOL log_open(void);
void log_close(void);
BOOL log_write(const WCHAR *line);
/* Called for every stored row newer than *newest. Return FALSE to stop the scan.
   *newest is updated to the newest sequence that was passed to the sink. */
typedef BOOL (*LogRowSink)(unsigned long long sequence, const WCHAR *text, void *context);
BOOL log_read(LogRowSink sink, void *context, unsigned long long *newest);
UINT log_row_height(void);
BOOL log_set_row_height(DWORD height);
