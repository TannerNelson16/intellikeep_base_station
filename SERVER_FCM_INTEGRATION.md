# Server-Side Firebase Cloud Messaging Integration

## Overview

This document explains how to integrate Firebase Cloud Messaging (FCM) into your Flask server to send instant push notifications to the Android app when tags go missing or return to range.

## Architecture

```
ESP32 Base Station
    ↓ (HTTP POST when tag goes missing)
Flask Server (/api/bases/{id}/notify_out_of_range)
    ↓ (Send FCM push notification)
Android App (INSTANT notification with zero battery drain!)
```

## Prerequisites

1. **Firebase Project Setup**:
   - Go to https://console.firebase.google.com/
   - Create a new project or use existing one
   - Add an Android app with package name: `com.example.intellikeep`
   - Download `google-services.json` and place it in `/work/base_station/app/app/`

2. **Get Firebase Admin SDK Credentials**:
   - In Firebase Console, go to Project Settings → Service Accounts
   - Click "Generate new private key"
   - Save the JSON file securely (e.g., `firebase-admin-key.json`)

## Server-Side Implementation

### Step 1: Install Firebase Admin SDK

```bash
pip install firebase-admin
```

### Step 2: Initialize Firebase in Your Flask App

Add to your `app.py` or `__init__.py`:

```python
import firebase_admin
from firebase_admin import credentials, messaging

# Initialize Firebase Admin SDK
cred = credentials.Certificate('path/to/firebase-admin-key.json')
firebase_admin.initialize_app(cred)
```

### Step 3: Add Database Table for FCM Tokens

Add a new table to store user FCM tokens:

```sql
CREATE TABLE user_fcm_tokens (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    user_id INTEGER NOT NULL,
    fcm_token TEXT NOT NULL UNIQUE,
    created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,
    updated_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,
    FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE
);
```

### Step 4: Add API Endpoint to Register FCM Tokens

```python
@app.route('/api/mobile/register_fcm', methods=['POST'])
@login_required
def register_fcm_token():
    \"\"\"Register or update user's FCM token for push notifications\"\"\"
    data = request.get_json()
    fcm_token = data.get('fcm_token')

    if not fcm_token:
        return jsonify({'error': 'Missing fcm_token'}), 400

    user_id = session.get('user_id')

    # Upsert FCM token
    db = get_db()
    db.execute('''
        INSERT INTO user_fcm_tokens (user_id, fcm_token, updated_at)
        VALUES (?, ?, CURRENT_TIMESTAMP)
        ON CONFLICT(fcm_token) DO UPDATE SET
            user_id = excluded.user_id,
            updated_at = CURRENT_TIMESTAMP
    ''', (user_id, fcm_token))
    db.commit()

    return jsonify({'success': True}), 200
```

### Step 5: Create Function to Send Push Notifications

```python
def send_tag_missing_notification(user_id, tag_name, base_name, tag_id):
    \"\"\"Send FCM push notification when a tag goes missing\"\"\"
    db = get_db()

    # Get all FCM tokens for this user
    tokens = db.execute('''
        SELECT fcm_token FROM user_fcm_tokens WHERE user_id = ?
    ''', (user_id,)).fetchall()

    if not tokens:
        print(f"No FCM tokens found for user {user_id}")
        return

    # Prepare FCM message
    for row in tokens:
        token = row['fcm_token']

        message = messaging.Message(
            data={
                'type': 'tag_missing',
                'tag_name': tag_name,
                'base_name': base_name,
                'tag_id': str(tag_id)
            },
            token=token,
            android=messaging.AndroidConfig(
                priority='high',  # Ensures immediate delivery
                notification=messaging.AndroidNotification(
                    title=f'⚠️ Tag Missing: {tag_name}',
                    body=f'{tag_name} is out of range from {base_name}',
                    channel_id='intellikeep_alerts',
                    priority='high'
                )
            )
        )

        try:
            response = messaging.send(message)
            print(f"Successfully sent FCM message: {response}")
        except Exception as e:
            print(f"Failed to send FCM to token {token[:10]}...: {e}")
            # Token might be invalid - consider removing it
            if 'not-registered' in str(e) or 'invalid-argument' in str(e):
                db.execute('DELETE FROM user_fcm_tokens WHERE fcm_token = ?', (token,))
                db.commit()

def send_tag_found_notification(user_id, tag_name, base_name, tag_id):
    \"\"\"Send FCM push notification when a tag returns to range\"\"\"
    db = get_db()

    tokens = db.execute('''
        SELECT fcm_token FROM user_fcm_tokens WHERE user_id = ?
    ''', (user_id,)).fetchall()

    if not tokens:
        return

    for row in tokens:
        token = row['fcm_token']

        message = messaging.Message(
            data={
                'type': 'tag_found',
                'tag_name': tag_name,
                'base_name': base_name,
                'tag_id': str(tag_id)
            },
            token=token,
            android=messaging.AndroidConfig(
                priority='default',
                notification=messaging.AndroidNotification(
                    title=f'✓ Tag Found: {tag_name}',
                    body=f'{tag_name} is back in range of {base_name}',
                    channel_id='intellikeep_alerts'
                )
            )
        )

        try:
            messaging.send(message)
        except Exception as e:
            print(f"Failed to send FCM: {e}")
```

### Step 6: Integrate with Out-of-Range Notifications

Update your existing `/api/bases/{base_id}/notify_out_of_range` endpoint:

```python
@app.route('/api/bases/<int:base_id>/notify_out_of_range', methods=['POST'])
def notify_out_of_range(base_id):
    \"\"\"ESP32 calls this when a tag goes out of range\"\"\"
    data = request.get_json()
    mac_address = data.get('mac_address')
    tag_name = data.get('tag_name')

    if not mac_address:
        return jsonify({'error': 'Missing mac_address'}), 400

    db = get_db()

    # Update tag status in database
    db.execute('''
        UPDATE tags SET present = 0 WHERE mac_address = ?
    ''', (mac_address,))
    db.commit()

    # Get base station info
    base = db.execute('SELECT * FROM base_stations WHERE id = ?', (base_id,)).fetchone()
    if not base:
        return jsonify({'error': 'Base station not found'}), 404

    # Get tag info
    tag = db.execute('SELECT * FROM tags WHERE mac_address = ?', (mac_address,)).fetchone()
    if not tag:
        return jsonify({'error': 'Tag not found'}), 404

    # Get the user who owns this base station
    user_id = base['user_id']  # Assuming you have this field

    # Send push notification to user
    send_tag_missing_notification(
        user_id=user_id,
        tag_name=tag_name or tag['name'],
        base_name=base['name'],
        tag_id=tag['id']
    )

    return jsonify({'success': True}), 200
```

### Step 7: (Optional) Add Endpoint for Tag Returns to Range

If you also want notifications when tags come back:

```python
@app.route('/api/bases/<int:base_id>/notify_in_range', methods=['POST'])
def notify_in_range(base_id):
    \"\"\"ESP32 calls this when a tag returns to range\"\"\"
    data = request.get_json()
    mac_address = data.get('mac_address')
    tag_name = data.get('tag_name')

    db = get_db()

    # Update tag status
    db.execute('''
        UPDATE tags SET present = 1 WHERE mac_address = ?
    ''', (mac_address,))
    db.commit()

    # Get base and tag info
    base = db.execute('SELECT * FROM base_stations WHERE id = ?', (base_id,)).fetchone()
    tag = db.execute('SELECT * FROM tags WHERE mac_address = ?', (mac_address,)).fetchone()

    if base and tag:
        send_tag_found_notification(
            user_id=base['user_id'],
            tag_name=tag_name or tag['name'],
            base_name=base['name'],
            tag_id=tag['id']
        )

    return jsonify({'success': True}), 200
```

## Testing

### 1. Test from Firebase Console

- Go to Firebase Console → Cloud Messaging
- Click "Send test message"
- Enter your FCM token (check Android logs for the token)
- Send a test notification

### 2. Test from Python

```python
# Quick test script
from firebase_admin import messaging

message = messaging.Message(
    data={
        'type': 'tag_missing',
        'tag_name': 'Test Tag',
        'base_name': 'Test Base',
        'tag_id': '1'
    },
    token='YOUR_FCM_TOKEN_HERE'
)

response = messaging.send(message)
print(f'Successfully sent: {response}')
```

### 3. Test End-to-End

1. Log in to the Android app
2. Unplug your NFC test tag from the ESP32
3. ESP32 detects tag is missing
4. ESP32 sends POST to `/api/bases/{id}/notify_out_of_range`
5. Server sends FCM push notification
6. **You get an instant notification on your phone!**

## Troubleshooting

### No Notifications Received

1. **Check FCM token is registered**:
   ```sql
   SELECT * FROM user_fcm_tokens;
   ```

2. **Check Firebase Admin SDK logs** in your server console

3. **Verify google-services.json** is in the Android app directory

4. **Check Android notification permission** is granted

5. **Test with Firebase Console** to isolate Android vs server issues

### Token Registration Fails

- Ensure `google-services.json` is in `/work/base_station/app/app/`
- Rebuild the Android app after adding Firebase
- Check Android logs: `adb logcat | grep Firebase`

### Messages Not Delivered

- FCM tokens expire if app is uninstalled - old tokens will fail
- Check server logs for `not-registered` or `invalid-argument` errors
- Ensure Android app is not in battery optimization mode

## Security Considerations

1. **Protect Firebase Admin Key**: Never commit `firebase-admin-key.json` to git
2. **Validate User Ownership**: Always verify the user owns the base station before sending notifications
3. **Rate Limiting**: Consider rate limiting to prevent notification spam
4. **Token Cleanup**: Periodically remove invalid/expired tokens from database

## Performance

- FCM is designed for millions of messages
- Typical delivery: < 1 second
- No polling = zero battery drain on mobile
- Server overhead: minimal (async fire-and-forget)

## Next Steps

1. **Add Firebase to Android**: Place `google-services.json` in `/work/base_station/app/app/`
2. **Rebuild Android app**: `./gradlew assembleDebug`
3. **Add server endpoints**: Implement the Python code above
4. **Test**: Unplug your test tag and watch for instant notifications!
