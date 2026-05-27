# Quick Setup Summary

## What I Fixed:

1. **Server-Side FCM Integration** ✓
   - Added `/api/v1/alerts` endpoint (matching what ESP32 actually calls)
   - Added FCM token registration endpoint
   - Created notification functions for missing/found tags
   - ESP32 integration is already working!

2. **Android Build Error** ✓
   - Created placeholder `google-services.json`
   - Added to `.gitignore`
   - App will now build

## What You Need to Do:

### 1. Get Real Firebase Credentials (REQUIRED for push notifications to work)

#### Server-Side:
1. Go to [Firebase Console](https://console.firebase.google.com/)
2. Project Settings → Service Accounts
3. Generate new private key
4. Save as `/work/base_station/web/firebase-admin-key.json`

#### Android-Side:
1. Same Firebase project
2. Add Android app
3. Package name: `com.example.intellikeep`
4. Download `google-services.json`
5. Replace `/work/base_station/app/app/google-services.json` with the real one

### 2. Rebuild Android App

```bash
cd /work/base_station/app
./gradlew assembleDebug
```

### 3. Restart Flask Server

The database table will be created automatically on first run.

## How It Works Now:

```
ESP32 detects tag missing
    ↓
POST /api/v1/alerts (already implemented in ESP32)
    ↓
Server creates observation (present=False)
    ↓
Server sends FCM push notification
    ↓
Android receives push INSTANTLY
    ↓
User sees notification
```

## Files Changed:

**Server:**
- [web/requirements.txt](web/requirements.txt) - Added firebase-admin
- [web/models.py](web/models.py) - Added UserFcmToken table
- [web/app.py](web/app.py) - Added FCM initialization, `/api/mobile/register_fcm`, `/api/v1/alerts`, notification functions

**Android:**
- Already complete from previous session
- Just needs real `google-services.json` to work

**ESP32:**
- No changes needed! Already sends to `/api/v1/alerts`

## Testing:

1. Add real Firebase credentials
2. Rebuild Android app
3. Log in to app (registers FCM token)
4. Simulate tag going out of range
5. Get instant notification!

See [FCM_SETUP_GUIDE.md](FCM_SETUP_GUIDE.md) for detailed instructions.
