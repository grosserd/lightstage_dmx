# LightStage – AI / Remote Control API (2.3)

LightStage can be controlled by AI programs (Claude and others, through MCP) and by your own scripts.
The API offers a **fixed list of commands**: patch fixtures, build trusses and stands, set programmer values,
create groups, palettes, snapshots and cues, look at a picture of the 3D view and save the show.
Nothing outside this list is reachable – no files, no settings, no program code.

## Switching it on

LightStage → tab **Output / Interface** → section **AI / remote control API**:

- **API active** (off by default) – port 8080 (changeable).
- **Copy token** – every request needs this token. **New token** makes the old one invalid.
- **AI may switch live** (off by default) – see *Live commands* below.
- **AI may save** (on by default) – `show.save` / `show.save_as`.
- The log below shows the last calls (time, client, command, result).

Help → **Connect AI (Claude, MCP)...** shows the lines to copy for Claude Code and Claude Desktop.

## Security

- The API listens on **127.0.0.1 only** – it cannot be reached from the network.
- Every request needs `Authorization: Bearer <token>`. The token is stored DPAPI-protected in `settings.json`.
- Requests from web pages are refused (an `Origin` header or a foreign `Host` name → 403), and there are no
  CORS headers – a website open in your browser cannot talk to LightStage.
- Every command that changes the set-up is **one undo step**, named in Edit → Undo
  (e.g. "Undo: AI: 4× MAC Aura added"). A batch is one step too.
- Saving copies the old file to `_ki_backup\<name>_<date>_<time>.lightstage` next to the show first
  (newest 20 kept). `show.save_as` takes a name only, saves in the folder of the open show and never overwrites
  another file.

## Live commands

| Kind | Commands | Rule |
|---|---|---|
| Always live | `group.set`, `snapshot.recall`, `snapshot.release`, `cue.go`, `cue.back`, `cue.stop`, `master.set`, `blackout` | need **AI may switch live** |
| Programmer | `programmer.set`, `programmer.home`, `fixture.aim`, `palette.apply` | free while no DMX output runs (only the visualizer changes); with Art-Net, sACN or USB output on they need **AI may switch live** |
| Everything else | set-up, reading, saving | always allowed (saving: **AI may save**) |

## MCP (Claude Desktop, Claude Code, other AI programs)

`lightstage-mcp.exe` (next to `LightStage.exe`; Linux: `lightstage-mcp`) is a small MCP server on stdio. It
reads port and token from LightStage's `settings.json` and turns every API command into an MCP tool
(`show.get` → `show_get`), plus a `batch` tool. New commands in LightStage appear without updating it.

- Claude Code: `claude mcp add lightstage -- "C:\...\lightstage-mcp.exe"`
- Claude Desktop: Settings → Developer → Edit Config, under `"mcpServers"`:
  `"lightstage": { "command": "C:\\...\\lightstage-mcp.exe" }`, then restart Claude.
- Options: `--settings <file>`, `--port <n>`, environment `LIGHTSTAGE_TOKEN` / `LIGHTSTAGE_PORT`,
  `--check` (is LightStage reachable?), `--version`.
- If LightStage is not running, the server offers one tool `connect_help` that explains what to do and
  announces the real tools once LightStage answers.
- `view_screenshot` returns a real image (JPEG) the AI can look at.

## HTTP (scripts)

```
GET  http://127.0.0.1:8080/api/v1/ping       {"ok":true,"app":"LightStage","protocol":1}
GET  http://127.0.0.1:8080/api/v1/commands   all commands with JSON Schemas of their arguments
POST http://127.0.0.1:8080/api/v1/call       {"cmd":"patch.add","args":{...}}
POST http://127.0.0.1:8080/api/v1/batch      {"label":"Rig front","calls":[{"cmd":...,"args":...}, ...]}
```

Header: `Authorization: Bearer <token>`, optional `X-LS-Client: <name>` (shown in the log).
Answers: `{"ok":true,"result":{...}}` or `{"ok":false,"error":{"code":"...","message":"..."}}`.
A batch stops at the first error and reports `done` (the calls before it stay, as one undo step).

```python
import json, urllib.request
TOKEN = "..."  # LightStage: Copy token
def call(cmd, **args):
    req = urllib.request.Request("http://127.0.0.1:8080/api/v1/call",
        data=json.dumps({"cmd": cmd, "args": args}).encode(),
        headers={"Authorization": "Bearer " + TOKEN, "X-LS-Client": "my script"})
    return json.load(urllib.request.urlopen(req))

par = call("library.search", query="par rgbw", limit=1)["result"]["results"][0]["defId"]
call("truss.add", a=[-5, 6, 0], b=[5, 6, 0])
call("patch.add", defId=par, count=6, name="PAR #", placement={"type": "truss", "truss": 0})
call("programmer.set", dimmer=1, color="#ff4000")
call("snapshot.record", name="Warm", fade=2)
```

Error codes: `bad_args`, `not_found`, `unknown_command`, `address_conflict`, `no_room`, `no_such_attr`,
`live_disabled`, `save_disabled`, `needs_name`, `file_exists`, `unauthorized` (401), `forbidden` (403),
`busy` (503: LightStage did not answer within 5 s), `internal`.

## Coordinates

Metres; origin = stage centre at hall floor level; **+x** = right seen from the audience, **+y** = up,
**+z** = towards the audience. Rotations `[x, y, z]` in degrees. `stage.get` gives the stage size and the
height of the stage floor (`stageFloorY`). Fixtures are addressed by `id`, trusses / stands / groups / cues
by `index`, snapshots and palettes by `uid` (all from `show.get`).

## Commands

The arguments of every command (JSON Schema) come from `GET /api/v1/commands`.

| Command | What it does |
|---|---|
| `show.get` | Overview of the open show: universes, fixtures (id, type, mode, DMX address, position in metres, mount), trusses, stands, groups, palettes, snapshots and cues. Call this first. |
| `fixture.get` | One fixture in detail: type, mode, address, position, and its attributes with the current programmer value 0..1. |
| `library.search` | Search the fixture library (manufacturer / model words). Returns defId and modes with channel counts for patching. |
| `library.get` | One fixture type with all modes and their channel lists. |
| `patch.add` | Add fixtures of one type: DMX addresses (first free ones, or from 'address' on; a full universe continues in the next), position, mount. Coordinates in metres: origin = stage centre at hall floor level, +x = right (seen from the audience), +y = up, +z = towards the audience. Rotation [x, y, z] in degrees. |
| `patch.update` | Change fixtures: name ('#' = number), mode, universe, address (one fixture), pos (one fixture), offset (move several), rot, invertPan, invertTilt, mount ("free", "truss <index>", "stand <index>"). Overlapping addresses are refused with the next free one. DMX values move with the address. Coordinates in metres: origin = stage centre at hall floor level, +x = right (seen from the audience), +y = up, +z = towards the audience. Rotation [x, y, z] in degrees. |
| `patch.remove` | Delete fixtures. A stand that carried only these fixtures is removed too. |
| `patch.readdress` | Give fixtures new DMX addresses one after the other, in the order of 'ids', from 'start' on; addresses of other fixtures are skipped. DMX values and channel mappings move along. |
| `universe.add` | Add the next DMX universe. |
| `stage.get` | Stage size, deck height (stage floor level), back wall, haze, environment. Coordinates in metres: origin = stage centre at hall floor level, +x = right (seen from the audience), +y = up, +z = towards the audience. Rotation [x, y, z] in degrees. |
| `stage.set` | Change the stage: width, depth, deck (bool), deckHeight, backWall (bool), wallHeight (metres), haze 0..1, environment ("hall" / "outdoor"). |
| `truss.add` | Add a straight truss from a to b (e.g. a=[-5,6,0], b=[5,6,0] is 10 m wide, 6 m high over the stage centre). Coordinates in metres: origin = stage centre at hall floor level, +x = right (seen from the audience), +y = up, +z = towards the audience. Rotation [x, y, z] in degrees. |
| `truss.update` | Move / resize a truss; mounted fixtures move with it. |
| `truss.remove` | Delete a truss; its fixtures stay where they are (free). Later truss indices shift down by one. |
| `stand.add` | Add a tripod stand: pos [x,y,z] on the floor (default: free spot beside the stage), height (top above pos.y), yaw (degrees; default towards the stage centre), bar (T-bar width, 0 = single spigot). |
| `stand.update` | Change a stand; fixtures on it move with it. |
| `stand.remove` | Delete a stand; its fixtures stay where they are (free). Later stand indices shift down by one. |
| `mount.auto` | Attach free fixtures that are close to a truss to that truss. |
| `programmer.set` | Set programmer values of fixtures (what record / snapshots take): dimmer 0..1, color ([r,g,b] 0..1 or "#rrggbb", mixes RGB/W/A/L, CMY or the colour wheel), kelvin, pan_deg / tilt_deg (from the centre), attrs {"zoom":0.5,"gobo":0.2,...} 0..1. Fixtures without an attribute are listed in 'skipped'. [LIVE while DMX output runs: then needs "KI darf live schalten"] |
| `programmer.home` | Home position: pan / tilt centre, shutter open, dimmer 0. [LIVE while DMX output runs: then needs "KI darf live schalten"] |
| `fixture.aim` | Point moving heads at a spot (sets pan / tilt). Coordinates in metres: origin = stage centre at hall floor level, +x = right (seen from the audience), +y = up, +z = towards the audience. Rotation [x, y, z] in degrees. [LIVE while DMX output runs: then needs "KI darf live schalten"] |
| `palette.apply` | Put a palette into the programmer of fixtures (default all that fit). [LIVE while DMX output runs: then needs "KI darf live schalten"] |
| `group.add` | Create a group fader: name, ids, kind "attribute" (attr, default dimmer) or "color", mode "programmer" (writes the value into the fixtures) or "submaster" (dimmer only, scales the finished output). |
| `group.update` | Change a group: name, ids, kind, attr, mode. |
| `group.remove` | Delete a group. Later group indices shift down by one. |
| `group.set` | Move a group fader: value 0..1 (colour groups: brightness), hue and sat 0..1 for colour groups. Live. [LIVE: needs "KI darf live schalten" in LightStage] |
| `palette.add` | Create a palette: kind "color" with color, or kind "position" from the current pan / tilt of the fixtures in ids (aim them first). Snapshots remember palette values: changing the palette later changes them too. |
| `palette.update` | Change a palette (name, color); snapshots and fixtures that use it follow. |
| `palette.remove` | Delete a palette (snapshot values stay as they are). |
| `snapshot.record` | Record the current programmer values (incl. running snapshots) of fixtures as a snapshot (a look / scene): name, ids (default all), fade seconds, master 0..1, withEffects (default true). |
| `snapshot.update` | Change a snapshot: name, fade, master; recapture = record its fixtures again (or the fixtures in ids). |
| `snapshot.remove` | Delete a snapshot. Cues that used it then only release. |
| `snapshot.recall` | Start (fade in) a snapshot. keepOthers: older snapshots with the same fixtures stay on. Live. [LIVE: needs "KI darf live schalten" in LightStage] |
| `snapshot.release` | Fade out one snapshot (uid) or all. Live. [LIVE: needs "KI darf live schalten" in LightStage] |
| `cue.add` | Add a cue to the cue list (a snapshot with fade and trigger). |
| `cue.update` | Change a cue. |
| `cue.remove` | Delete a cue. |
| `cue.move` | Move a cue to another place in the list. |
| `cue.go` | GO: the next cue, or the cue at index. Live. [LIVE: needs "KI darf live schalten" in LightStage] |
| `cue.back` | Back to the previous cue. Live. [LIVE: needs "KI darf live schalten" in LightStage] |
| `cue.stop` | Stop the cue list: release its snapshots. Live. [LIVE: needs "KI darf live schalten" in LightStage] |
| `master.set` | Grand master 0..10 (1 = 100 %). Live. [LIVE: needs "KI darf live schalten" in LightStage] |
| `blackout` | Blackout on (master 0) or off (master back to the value before). Live. [LIVE: needs "KI darf live schalten" in LightStage] |
| `show.save` | Save the open show into its file. The previous file is copied to _ki_backup next to it first (newest 20 kept). An unnamed show needs show.save_as. |
| `show.save_as` | Save the show under a new name in the folder of the open show (unnamed show: the Shows folder next to LightStage). Only a name, no folder; an existing other file is never overwritten. |
| `show.backups` | List the AI backups of the open show (oldest first). They can be opened in LightStage with File > Open. |
| `view.focus` | Turn the 3D view camera: frame fixtures (ids), or set target [x,y,z], yaw (degrees around the vertical; 0 = from the audience), pitch (degrees, up = positive), dist (metres). Coordinates in metres: origin = stage centre at hall floor level, +x = right (seen from the audience), +y = up, +z = towards the audience. Rotation [x, y, z] in degrees. |
| `view.screenshot` | A JPEG picture of the 3D visualizer from the current camera (view.focus), with beams, haze and colours as they are now. Use it to check your work. |
| `undo` | Undo the last change of the show set-up (same as Ctrl+Z). Live values are not affected. |
| `redo` | Redo the last undone change (same as Ctrl+Y). |
| `batch` (MCP) | Several commands as one undo step (same as POST /api/v1/batch). |
