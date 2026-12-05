#pragma once
#include "types.h"

// An open record is an exclusive delivery claim. Closing it leaves it pending.
HANDLE outbox_save(const WCHAR *user, const Song *song, int64_t start);
typedef BOOL (*OutboxVisitor)(HANDLE record, const Song *song, int64_t start, const WCHAR *token);
BOOL outbox_recover(const WCHAR *user, const WCHAR *token, OutboxVisitor accept);
BOOL outbox_ack(HANDLE record);
