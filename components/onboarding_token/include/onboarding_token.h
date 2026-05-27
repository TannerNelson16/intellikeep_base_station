#pragma once
#include <stddef.h>
#include <stdbool.h>

// Generate a new token, store with expiry_seconds from now. token_out must hold at least 17 bytes (16 hex + NUL).
void onboarding_token_new(char *token_out, size_t outlen, int expiry_seconds);
// Verify and consume a token (one-time). Returns true if valid and removed.
bool onboarding_token_consume(const char *token);