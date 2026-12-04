#pragma once
#include "types.h"

BOOL lb_start(HWND window);
void lb_token_cleared(void);
void lb_validate(const WCHAR *token);
struct ResumeSession;
void lb_count(ListenClock *clock, struct ResumeSession *session, const Song *song, BOOL nonMusic);
void lb_checkpoint(ListenClock *clock, struct ResumeSession *session);
void lb_share_receipt(const ListenClock *from, ListenClock *to, struct ResumeSession *session, const Song *song);
void lb_presence(const Song *song);
BOOL lb_has_status(void);
BOOL lb_display(HWND status, HWND token, HWND button, BOOL appleEnabled);
void lb_stop(void);
