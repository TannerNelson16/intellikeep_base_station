# Firebase Setup - Step-by-Step Guide

## Overview

You need **TWO files** from Firebase:
1. `firebase-admin-key.json` - For the **server** to send notifications
2. `google-services.json` - For the **Android app** to receive notifications

Both come from the **same Firebase project**.

---

## Step 1: Create Firebase Project

### 1.1 Go to Firebase Console
- Open: https://console.firebase.google.com/
- Click **"Add project"** (or select existing project)

### 1.2 Create/Select Project
- Project name: `IntelliKeep` (or any name you want)
- Click **Continue**
- Disable Google Analytics (optional - not needed for this)
- Click **Create project**
- Wait for it to finish, then click **Continue**

---

## Step 2: Get Server Credentials (firebase-admin-key.json)

### 2.1 Go to Project Settings
- Click the **gear icon** (⚙️) next to "Project Overview"
- Select **"Project settings"**

### 2.2 Go to Service Accounts Tab
- Click **"Service accounts"** tab at the top

### 2.3 Generate Private Key
- You'll see: "Firebase Admin SDK"
- Click **"Generate new private key"**
- A popup will appear - click **"Generate key"**
- A JSON file will download automatically

### 2.4 Save the File
```bash
# Move the downloaded file to your server directory
mv ~/Downloads/intellikeep-*.json /work/base_station/web/firebase-admin-key.json
```

**IMPORTANT**: Never commit this file to git! It's already in `.gitignore`.

---

## Step 3: Add Android App to Firebase

### 3.1 Go Back to Project Overview
- Click **"Project Overview"** at the top left

### 3.2 Add Android App
- Click the **Android icon** to add an Android app
- Or click **"Add app"** → **Android**

### 3.3 Fill in Android App Details
- **Android package name**: `com.example.intellikeep`
  - ⚠️ Must be EXACTLY this - it matches your Android app
- **App nickname** (optional): "IntelliKeep Android"
- **Debug signing certificate SHA-1** (optional): Leave blank for now
- Click **"Register app"**

### 3.4 Download google-services.json
- Click **"Download google-services.json"**
- A file will download

### 3.5 Replace Placeholder File
```bash
# Move the downloaded file to replace the placeholder
mv ~/Downloads/google-services.json /work/base_station/app/app/google-services.json
```

This replaces the placeholder I created.

### 3.6 Continue Through Setup
- Click **"Next"** (skip Firebase SDK setup - already done)
- Click **"Next"** (skip verification)
- Click **"Continue to console"**

---

## Step 4: Verify Files Are in Place

```bash
# Check server file exists
ls -lh /work/base_station/web/firebase-admin-key.json

# Check Android file exists
ls -lh /work/base_station/app/app/google-services.json

# Verify Android file is real (should have your project ID)
grep project_id /work/base_station/app/app/google-services.json
```

You should see your actual Firebase project ID, not "intellikeep-placeholder".

---

## Step 5: Rebuild Android App

```bash
cd /work/base_station/app
./gradlew clean assembleDebug
```

---

## Step 6: Restart Flask Server

The server will automatically detect the Firebase key and initialize FCM.

Check server logs for:
```
Firebase Admin SDK initialized successfully
```

---

## Verification Checklist

- [ ] Firebase project created
- [ ] `firebase-admin-key.json` downloaded and placed in `/work/base_station/web/`
- [ ] Android app added to Firebase project with package name `com.example.intellikeep`
- [ ] `google-services.json` downloaded and placed in `/work/base_station/app/app/`
- [ ] Android app rebuilds without errors
- [ ] Server shows "Firebase Admin SDK initialized successfully"

---

## Common Issues

### "File google-services.json is missing"
- Make sure file is in `/work/base_station/app/app/google-services.json`
- Check it's the real file, not the placeholder
- Rebuild: `./gradlew clean assembleDebug`

### "Firebase Admin SDK failed to initialize"
- Check `firebase-admin-key.json` path is correct
- Verify it's a valid JSON file
- Check server logs for specific error

### "No FCM tokens found for user"
- User hasn't logged in to the Android app yet
- FCM token only registers after first login

---

## What Happens After Setup

1. **User logs in to Android app**
   - App gets FCM token from Firebase
   - App sends token to server (`POST /api/mobile/register_fcm`)
   - Server stores token in database

2. **ESP32 detects tag missing**
   - ESP32 sends alert to server (`POST /api/v1/alerts`)
   - Server creates database observation
   - Server sends FCM notification using stored token

3. **User gets instant notification**
   - Firebase delivers push to Android device
   - App displays notification
   - User sees "Tag Missing: [Name]"

---

## Testing

After setup, test with:

```bash
# From Android device logs
adb logcat | grep -i firebase

# Look for:
# "FCM token: <long token string>"
# "Successfully registered FCM token"
```

Then simulate a tag going missing and you should get a notification within 1 second!

---

## Security Notes

- **NEVER commit firebase-admin-key.json** - it's already in `.gitignore`
- Treat it like a password - it has full access to your Firebase project
- If accidentally exposed, regenerate the key in Firebase Console
- `google-services.json` is safe to commit (contains public config only)
