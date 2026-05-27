# Tag Name Integration

## Overview
This document describes the changes made to enable tag names to be transmitted from the ESP32 base station to the server and stored in the database.

## Changes Made

### Server-Side Changes (Python/Flask)

#### 1. `website/app.py` - Updated Observation Endpoint
**File:** `/work/base_station/website/app.py`
**Lines:** 308-349

**Changes:**
- Modified `api_submit_observations()` to accept optional `tag_name` or `name` field in observation JSON
- When creating a new tag: uses provided name or defaults to MAC address
- When updating an existing tag: updates the name if provided and different from current

**Code:**
```python
# Get tag name from observation data (if provided by ESP32)
tag_name = obs_data.get('tag_name') or obs_data.get('name')

if not tag:
    # Auto-create tag if it doesn't exist
    tag = Tag(
        base_id=base.base_id,
        mac_address=mac_address,
        tag_name=tag_name or mac_address  # Use provided name or default to MAC
    )
    db.session.add(tag)
    db.session.flush()
else:
    # Update tag name if provided and different from current
    if tag_name and tag.tag_name != tag_name:
        tag.tag_name = tag_name
```

#### 2. `website/app.py` - Timestamp Formatting
**Lines:** 506-532

**Changes:**
- Added `format_datetime` filter to format timestamps as "November 6, 2025 2:34pm"
- Month name capitalized, AM/PM in lowercase
- Timezone-aware conversion applied

**Updated Templates:**
- `templates/dashboard.html:38` - Uses `|format_datetime` filter
- `templates/base_detail.html:64` - Uses `|format_datetime` filter

---

### ESP32 Base Station Changes (C)

#### 1. `components/server_bridge/include/server_bridge.h` - Updated API
**File:** `/work/base_station/components/server_bridge/include/server_bridge.h`
**Lines:** 33-51

**Changes:**
- Added `const char *tag_name` parameter to `server_bridge_submit_observation()`
- Parameter is optional (can be NULL to use MAC address as fallback)

**Function Signature:**
```c
esp_err_t server_bridge_submit_observation(
    const uint8_t mac[6],
    const char *tag_name,        // ← NEW PARAMETER
    uint8_t battery,
    bool tamper,
    uint8_t reason,
    int8_t rssi,
    bool present
);
```

#### 2. `components/server_bridge/server_bridge.c` - Implementation
**File:** `/work/base_station/components/server_bridge/server_bridge.c`
**Lines:** 183-217

**Changes:**
- Updated function implementation to include `tag_name` parameter
- Adds `tag_name` to JSON payload if provided (non-NULL and not empty)

**Code:**
```c
cJSON_AddStringToObject(root, "mac_address", mac_str);

// Add tag_name if provided (optional)
if (tag_name && tag_name[0] != '\0') {
    cJSON_AddStringToObject(root, "tag_name", tag_name);
}

cJSON_AddNumberToObject(root, "battery", battery);
// ... rest of fields
```

**Example JSON Output:**
```json
{
  "mac_address": "AA:BB:CC:DD:EE:FF",
  "tag_name": "Front Door Tag",
  "battery": 85,
  "tamper": false,
  "reason": 0,
  "rssi": -65,
  "present": true
}
```

#### 3. `components/whitelist/whitelist.c` - Caller Updated
**File:** `/work/base_station/components/whitelist/whitelist.c`
**Lines:** 253-268

**Changes:**
- Updated call to `server_bridge_submit_observation()` to pass tag name from whitelist entry
- Tag name is stored in `whitelist_entry_t.name` field (already existed)

**Code:**
```c
void whitelist_update_observation(const uint8_t mac[6], uint8_t battery, bool tamper, uint8_t reason, int8_t rssi) {
    int idx = find_entry(mac);
    if (idx < 0) {
        return;
    }
    whitelist_entry_t *entry = &s_entries[idx];
    entry->seen = true;
    entry->last_battery = battery;
    entry->last_tamper = tamper;
    entry->last_reason = reason;
    entry->last_rssi = rssi;
    entry->last_seen_us = esp_timer_get_time();

    // Submit observation to server with tag name
    server_bridge_submit_observation(mac, entry->name, battery, tamper, reason, rssi, true);
}
```

---

## Data Flow

### 1. Tag Registration (via Web UI)
```
User → Web UI → POST /base/tags
       ↓
  Add tag with name to whitelist
       ↓
  Store in NVS on ESP32
       ↓
  Tag entry includes: MAC + Name
```

### 2. Observation Submission (ESP32 → Server)
```
BLE Tag Detected
      ↓
Whitelist lookup (find entry by MAC)
      ↓
Get tag name from whitelist entry
      ↓
server_bridge_submit_observation(mac, entry->name, battery, tamper, reason, rssi, true)
      ↓
Build JSON with tag_name field
      ↓
POST /api/v1/observations
      ↓
Server creates/updates tag with provided name
```

### 3. Display (Server → Web UI)
```
Web UI requests tag list
      ↓
Server queries database
      ↓
Returns tags with names
      ↓
Web UI displays friendly names instead of MAC addresses
```

---

## Testing

### Test Case 1: New Tag with Name
1. Register tag via web UI with name "Front Door"
2. ESP32 detects tag and sends observation
3. Verify JSON includes `"tag_name": "Front Door"`
4. Verify server creates tag with name "Front Door"
5. Verify web UI displays "Front Door" instead of MAC

### Test Case 2: Existing Tag - Name Update
1. Tag exists with name "Door 1"
2. User renames to "Front Door" via web UI
3. ESP32 sends observation with new name
4. Verify server updates tag name to "Front Door"
5. Verify web UI reflects new name

### Test Case 3: Tag Without Name
1. Tag exists but no name assigned (empty string)
2. ESP32 sends observation with NULL/empty tag_name
3. Verify JSON excludes `tag_name` field
4. Verify server uses MAC address as tag name (fallback)

### Test Case 4: Backward Compatibility
1. Old firmware sends observation without `tag_name` field
2. Verify server still accepts and processes observation
3. Verify tag defaults to MAC address as name

---

## Benefits

1. **User-Friendly Display**: Tags show as "Front Door" instead of "AA:BB:CC:DD:EE:FF"
2. **Automatic Sync**: Names entered via web UI automatically sync to server
3. **Backward Compatible**: Old observations without names still work
4. **Flexible Naming**: Names can be updated and changes propagate automatically
5. **Database Consistency**: Single source of truth for tag names in server database

---

## Database Schema

The tag name is stored in the `tags` table:

```sql
CREATE TABLE tags (
    tag_id INT AUTO_INCREMENT PRIMARY KEY,
    base_id INT NOT NULL,
    mac_address VARCHAR(17) NOT NULL,
    tag_name VARCHAR(255),              -- ← Stores the friendly name
    enrollment_token VARCHAR(64),
    enrolled_at DATETIME DEFAULT CURRENT_TIMESTAMP,
    is_active BOOLEAN DEFAULT TRUE,

    FOREIGN KEY (base_id) REFERENCES base_stations(base_id),
    UNIQUE (base_id, mac_address)
);
```

---

## Files Modified Summary

### Server (Python/Flask)
1. `website/app.py` - API endpoint + timestamp filter
2. `website/templates/dashboard.html` - Timestamp formatting
3. `website/templates/base_detail.html` - Timestamp formatting
4. `website/README.md` - Updated API documentation
5. `website/CHANGELOG.md` - Version history

### ESP32 Firmware (C)
1. `components/server_bridge/include/server_bridge.h` - Function signature
2. `components/server_bridge/server_bridge.c` - Implementation
3. `components/whitelist/whitelist.c` - Function caller

---

## Future Enhancements

1. **Tag Rename via Server**: Add endpoint to rename tags from web UI
2. **Bulk Import**: Import tag names from CSV file
3. **Name Validation**: Add length/character restrictions on tag names
4. **Duplicate Detection**: Warn if multiple tags have same name
5. **Name History**: Track tag name changes in audit log

---

## Rollback Procedure

If issues occur, you can rollback changes:

### Server Rollback:
```bash
cd /work/base_station/website
git checkout <previous-commit> app.py
git checkout <previous-commit> templates/dashboard.html
git checkout <previous-commit> templates/base_detail.html
```

### ESP32 Rollback:
Revert the three modified C files and rebuild firmware.

**Note**: Rollback only affects new observations. Existing tag names in database will remain.
