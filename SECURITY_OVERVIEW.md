# Security changes and synopsis

## Summary
This update focuses on four areas: session integrity, credential protection, request forgery defenses, and account abuse controls. It also removes sensitive API keys from mobile responses and documents required server-side configuration.

## Detailed changes

### 1) Session and cookie hardening
- Enforced a non-default `SECRET_KEY` so session cookies cannot be forged. The server now refuses to start unless `SECRET_KEY` is set (override with `ALLOW_INSECURE_DEV=true` only for local development).
- Hardened cookies with HTTP-only, SameSite, and secure flags so browser sessions are harder to steal or replay over mixed content.

Why: Flask session cookies are signed; a default or predictable secret allows attackers to forge a login session. Cookie attributes are cheap, effective defenses against XSS and CSRF workflows.

### 2) CSRF protection on browser forms
- Added a CSRF token generator stored in the session and injected into all HTML forms.
- Added a server-side check for unsafe methods (POST/PUT/PATCH/DELETE) on non-API routes.

Why: Browser endpoints were using cookie-based sessions without any CSRF token, so a malicious site could force authenticated users to submit forms. The token prevents cross-site requests from being accepted.

### 3) Account lockout and abuse controls
- Enforced account lockout after a configurable number of failed attempts using `MAX_FAILED_LOGIN_ATTEMPTS` and `ACCOUNT_LOCKOUT_MINUTES`.
- Added `account_locked_until` to make lockouts temporary and self-healing.
- Reset failed attempts on successful login and track `last_login` for audit visibility.

Why: Rate limiting alone (especially with in-memory per-IP limits) does not prevent credential-stuffing or distributed attacks. Lockouts slow attackers while remaining user-friendly.

### 4) Email verification token protection
- Verification tokens are now stored as SHA-256 hashes with a secret key pepper, rather than plaintext tokens.
- Verification links are validated against hashed tokens; legacy raw tokens still work for compatibility.

Why: If the database is exfiltrated, raw verification tokens allow immediate account takeover. Hashing removes that shortcut.

### 5) Sensitive API key exposure removed from mobile
- The mobile base list no longer exposes base station API keys. These are high-value credentials used for device-server trust and should not be sent to clients that do not require them.

Why: Mobile devices are higher-risk environments; API keys should stay server-side unless absolutely required.

## Files changed
- `base_station/web/app.py`: CSRF handling, cookie hardening, account lockout, token hashing, secret enforcement, removed API key from mobile response.
- `base_station/web/models.py`: `account_locked_until` field added.
- `base_station/web/templates/*.html`: CSRF hidden input added to all POST forms.
- `base_station/web/templates/emails/verify_email.*`: already present from prior pass; unchanged here.
- `base_station/web/database_schema.sql` and `base_station/web/database_schema_user.sql`: `account_locked_until` added.

## New/updated environment variables
Required in production:
- `SECRET_KEY`: must be set to a strong random value.
- `PUBLIC_BASE_URL`: recommended so verification links are not derived from Host headers.
- `SMTP_HOST`, `SMTP_USERNAME`, `SMTP_PASSWORD`: for verification emails.

Optional tunables:
- `ALLOW_INSECURE_DEV=true`: allows server to start with default secret for local dev only.
- `SESSION_COOKIE_SECURE=true|false`
- `MAX_FAILED_LOGIN_ATTEMPTS` (default 5)
- `ACCOUNT_LOCKOUT_MINUTES` (default 15)

## General cybersecurity synopsis
This pass closes common web application gaps: session forgery risk, missing CSRF, and weak brute-force defenses. It reduces the blast radius of a database leak by hashing verification tokens, and it prevents accidental leakage of base station API keys through mobile APIs. Together, these changes improve identity integrity, reduce account takeover risk, and harden the primary web surface against common OWASP Top 10 issues.

## Follow-up ideas (not implemented here)
- Move mobile auth from cookies to short-lived access tokens + refresh tokens.
- Add per-user or per-credential rate limiting alongside IP-based limits.
- Add structured audit logging for auth events and admin actions.
