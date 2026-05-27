# Firebase Cloud Messaging - Complete Setup Guide

## Server-Side Setup (COMPLETE ✓)

I've completed all the server-side FCM integration for you:

### What I Did:

1. **Added firebase-admin to requirements.txt** ✓
   - Version 6.5.0 installed

2. **Updated models.py** ✓
   - Added `UserFcmToken` model to store device tokens

3. **Updated app.py** ✓
   - Initialized Firebase Admin SDK
   - Added `/api/mobile/register_fcm` endpoint
   - Created `send_tag_missing_notification()` function
   - Created `send_tag_found_notification()` function
   - Added `/api/v1/base/notify_out_of_range` endpoint
   - Added `/api/v1/base/notify_in_range` endpoint

### What You Need to Do:

#### 1. Get Firebase Admin Key

1. Go to [Firebase Console](https://console.firebase.google.com/)
2. Select your project (or create one)
3. Go to **Project Settings** → **Service Accounts**
4. Click **"Generate new private key"**
5. Save the JSON file as `/work/base_station/web/firebase-admin-key.json`

#### 2. Add Android App to Firebase Project

1. In Firebase Console, click **"Add app"** → **Android**
2. Package name: `com.example.intellikeep`
3. Download `google-services.json`
4. Place it in `/work/base_station/app/app/google-services.json`

#### 3. Rebuild Android App

```bash
cd /work/base_station/app
./gradlew assembleDebug
```

#### 4. Restart Flask Server

The server will automatically:
- Initialize Firebase Admin SDK
- Create the `user_fcm_tokens` table
- Start sending push notifications when tags go missing

## Android-Side Setup (COMPLETE ✓)

All Android code is ready:

- ✓ Firebase dependencies added
- ✓ FCM service created ([IntelliKeepMessagingService.kt](app/app/src/main/java/com/example/intellikeep/fcm/IntelliKeepMessagingService.kt))
- ✓ Token registration on login
- ✓ Notification display service
- ✓ API endpoint integration

## How It Works

### Flow:

```
1. User logs in on Android app
   ↓
2. App gets FCM token from Firebase
   ↓
3. App sends token to server: POST /api/mobile/register_fcm
   ↓
4. Server stores token in database
   ↓
5. ESP32 detects tag missing
   ↓
6. ESP32 sends: POST /api/v1/base/notify_out_of_range
   ↓
7. Server sends FCM push notification
   ↓
8. Android app receives push INSTANTLY
   ↓
9. Notification displayed to user
```

### ESP32 Integration:

Your ESP32 is already configured to send alerts! When it detects a tag is out of range, it calls:

```cpp
POST https://intellikeep.net/api/v1/alerts
Headers:
  X-API-Key: <base_station_api_key>
  Content-Type: application/json

Body:
{
  "mac_address": "AA:BB:CC:DD:EE:FF",
  "tag_name": "My Tag",
  "status": "out_of_range",
  "message": "Tag handshake failed - weak signal or out of range"
}
```

The server automatically:
- Creates a database observation with `present=False`
- Sends instant FCM push notification to the user's phone

## Testing

### 1. Test FCM Token Registration

```bash
# Log in to the app, check server logs for:
# "Successfully registered FCM token"
```

### 2. Test Notification Manually (Python)

```python
cd /work/base_station/web
PYTHONPATH=venv/lib/python3.12/site-packages:$PYTHONPATH python3

from firebase_admin import messaging

message = messaging.Message(
    data={
        'type': 'tag_missing',
        'tag_name': 'Test Tag',
        'base_name': 'Test Base',
        'tag_id': '1'
    },
    token='YOUR_FCM_TOKEN_HERE',
    android=messaging.AndroidConfig(
        priority='high',
        notification=messaging.AndroidNotification(
            title='Tag Missing: Test Tag',
            body='Test Tag is out of range from Test Base',
            channel_id='intellikeep_alerts',
            priority='high'
        )
    )
)

response = messaging.send(message)
print(f'Successfully sent: {response}')
```

### 3. Test End-to-End

1. Log in to Android app
2. Have ESP32 call `/api/v1/base/notify_out_of_range`
3. You should get an INSTANT notification!

## Troubleshooting

### No notifications received

- Check that `google-services.json` is in the right location
- Rebuild the Android app
- Check server logs for FCM errors
- Verify Firebase Admin key is valid

### "Firebase key not found" in server logs

- Place `firebase-admin-key.json` in `/work/base_station/web/`
- Restart the Flask server

### Token registration fails

- Ensure app has notification permission
- Check Android logs: `adb logcat | grep Firebase`

## Security Notes

- **NEVER commit `firebase-admin-key.json` to git**
- Add it to `.gitignore`
- FCM tokens are stored securely in the database
- Invalid tokens are automatically cleaned up
