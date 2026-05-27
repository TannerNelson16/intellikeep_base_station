# IntelliKeep Server Integration Guide

## Overview

The ESP32 base station now automatically sends tag observations to your Flask server in real-time.

## Architecture

```
ESP32 Base Station
   ↓ (BLE scan)
Tag broadcasts → Observation recorded
   ↓ (HTTP POST)
Flask Server (/api/v1/observations)
   ↓
MySQL Database
```

## Setup Instructions

### 1. Register Base Station on Server

First, register your base station through the Flask web interface:

1. Log into your Flask server at `https://yourserver.com`
2. Navigate to "Register Base Station" (you'll need to add this route - see Flask code below)
3. Enter a name for your base station (e.g., "Office Base")
4. Copy the generated API key - **you'll need this!**

### 2. Configure ESP32 Base Station

Connect to your ESP32 base station's web interface (usually at `http://192.168.4.1` or its IP address):

1. Go to the **Settings** panel
2. Scroll to **Server Configuration** section (after MQTT settings)
3. Enter:
   - **Server URL**: `https://yourserver.com` (your Flask server URL)
   - **API Key**: Paste the API key from step 1
4. Click **Save Server Settings**

### 3. Verify Connection

Check the base station logs:
```
SERVER: Server bridge configured: https://yourserver.com
SERVER: Heartbeat OK
```

Check your server dashboard - you should see:
- Base station listed with "last_seen" timestamp updating
- Tag observations appearing in real-time

## How It Works

### Automatic Data Flow

1. **Tag Broadcasts**: BLE tags broadcast their status (battery, tamper, RSSI)
2. **Base Receives**: ESP32 scans and receives the advertisement
3. **Whitelist Check**: Only whitelisted tags are processed
4. **Dual Output**:
   - Sent to MQTT broker (Home Assistant)
   - Sent to Flask server (Cloud database)
5. **Server Stores**: Flask API stores in MySQL with timestamp

### Heartbeat System

- Base station sends heartbeat every 60 seconds
- Updates `last_seen` timestamp in database
- Allows you to monitor if base stations go offline

## API Endpoints (Already Implemented)

Your ESP32 uses these Flask endpoints:

### POST /api/v1/observations
Submit tag telemetry data

**Headers:**
```
X-API-Key: <your-api-key>
Content-Type: application/json
```

**Body:**
```json
{
  "mac_address": "AA:BB:CC:DD:EE:FF",
  "battery": 85,
  "tamper": false,
  "reason": 0,
  "rssi": -65,
  "present": true
}
```

### GET /api/v1/base/info
Get base station info (also updates last_seen as heartbeat)

**Headers:**
```
X-API-Key: <your-api-key>
```

## ESP32 Configuration Storage

Server settings are stored in NVS:
- Key: `srv_url` - Server URL
- Key: `srv_key` - API key

## Troubleshooting

### Base Station Not Connecting

1. Check server URL is correct (include https://)
2. Verify API key is correct
3. Check firewall allows HTTPS from ESP32
4. View ESP32 logs: `idf.py monitor`

### Observations Not Appearing

1. Verify tags are whitelisted on base station
2. Check tags are actually broadcasting
3. Review server logs for API errors
4. Verify MySQL database connection

### Common Error Codes

- `401 Unauthorized`: Invalid or missing API key
- `403 Forbidden`: API key doesn't match any base station
- `500 Internal Server Error`: Database connection issue

## Security Notes

- API keys are 48-byte URL-safe tokens (very secure)
- Always use HTTPS in production
- API keys are stored encrypted in NVS
- Each base station has unique API key
- Keys can be rotated through Flask admin panel

## Flask Server Addition Needed

Add this route to your Flask app.py to complete the registration flow:

```python
@app.route("/base/register", methods=['GET', 'POST'])
@login_required
def register_base():
    """Register a new base station"""
    if request.method == 'POST':
        base_name = request.form.get('base_name')
        mac_address = request.form.get('mac_address')  # Optional

        if not base_name:
            flash('Base name is required', 'error')
            return render_template("register_base.html")

        # Generate API key
        import secrets
        api_key = secrets.token_urlsafe(48)

        base = BaseStation(
            user_id=current_user.user_id,
            base_name=base_name,
            mac_address=mac_address,
            api_key=api_key
        )

        db.session.add(base)
        db.session.commit()

        flash(f'Base station registered! API Key: {api_key}', 'success')
        return render_template("register_base.html", api_key=api_key, base=base)

    return render_template("register_base.html")
```

Create `templates/register_base.html`:

```html
{% extends "base.html" %}
{% block content %}
<h2>Register Base Station</h2>

{% if api_key %}
<div class="alert alert-success">
    <h3>Base Station Registered!</h3>
    <p><strong>Name:</strong> {{ base.base_name }}</p>
    <p><strong>API Key:</strong> <code>{{ api_key }}</code></p>
    <p class="text-danger"><strong>IMPORTANT:</strong> Save this API key now! It will not be shown again.</p>
    <p>Configure your ESP32 with this API key to connect to the server.</p>
</div>
<a href="{{ url_for('dashboard') }}" class="btn btn-primary">Go to Dashboard</a>
{% else %}
<form method="POST">
    <div class="form-group">
        <label>Base Station Name</label>
        <input type="text" name="base_name" class="form-control" required>
    </div>
    <div class="form-group">
        <label>MAC Address (optional)</label>
        <input type="text" name="mac_address" class="form-control" placeholder="AA:BB:CC:DD:EE:FF">
    </div>
    <button type="submit" class="btn btn-primary">Register</button>
</form>
{% endif %}
{% endblock %}
```

## Files Created/Modified

### New Files:
- `components/server_bridge/server_bridge.c` - HTTP client for server communication
- `components/server_bridge/include/server_bridge.h` - Server bridge API
- `components/server_bridge/CMakeLists.txt` - Build configuration

### Modified Files:
- `components/whitelist/whitelist.c` - Calls server_bridge_submit_observation()
- `components/whitelist/CMakeLists.txt` - Added server_bridge dependency
- `components/status_server/status_server.c` - Added /api/server endpoint
- `components/status_server/CMakeLists.txt` - Added server_bridge dependency
- `main/main.c` - Initialize server_bridge on startup

## Testing

1. Flash updated firmware to ESP32
2. Register base station on server, get API key
3. Configure ESP32 with server URL and API key
4. Add a tag to whitelist
5. Trigger tag broadcast
6. Check server dashboard - observation should appear!

## Next Steps

- Add presence detection views in Flask
- Create alert rules for missing tags
- Build mobile app using server API
- Add historical data visualization
- Implement tag configuration sync
