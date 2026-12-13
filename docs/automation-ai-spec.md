# Velix automation config — spec for LLMs

Task: output ONE complete JSON config (the top-level object below) that implements the user's request.
Rules: use only fields listed here; never invent fields; all `id`s unique; comments only as whole lines starting with `//`;
the user's language may be Chinese — keep `name`/`message` in the user's language.

## Runtime model (read first)
- Device output is split into lines at `\n`, `\r\n` or lone `\r`; text without newline becomes a line after 100 ms idle.
- Rules check every line; a match starts a flow. Only ONE flow runs at a time; while it runs, rules are ignored (not queued).
  To skip a re-print (e.g. device reboots after flashing), keep the flow running through it (wait for that output).
- Steps run top to bottom. `wait` sees only lines arriving AFTER it starts (the rule-trigger line is not seen).
- `if` tests the line captured by the most recent `wait` (pattern: `wait` for the line, then `if` with the same `extract`).
- `return` ends the current flow (inside `call`: ends only the subflow). Failure (timeout, failed subflow, `return fail`) stops the flow.
- `repeat` runs `steps` `times` times and/or until `until` holds (checked after each pass, like `if`).
- `goto` (and `wait` `onTimeout:"goto"`) jumps to a step id in the same step list or an enclosing one (same flow):
  jumping out of a `repeat` ends it; never into another branch/loop. Ids used as targets must be unique.
- 10000 steps in a row without a wait/delay/transfer/user prompt = endless loop → flow fails. Put a `wait` or `delay` in every loop.
- `notify` with `wait:true` pauses until the user clicks Continue (Stop/close cancels the flow). Without `wait` it never pauses.

## Field reference
The JSON Schema appended below is authoritative for fields, types, enums and defaults. Notes it cannot express:
- Runtime variables: names written by `set` or `wait.saveAs` are substituted when each step runs, not at load;
  they need no declaration (initial value = the `variables` entry, else ""). `set` does no arithmetic.
  `if`/`until` with `variable` test that variable's value instead of the last waited line. Rules can't use runtime-only names.
- Variables: plain text (`"NAME": "value"`) or file-bound (`{"value": tag-or-name, "fileBy": "tag"|"name"}`).
  Any JSON string in flows/rules may contain `${NAME}` (substring OK: `"SET ${N}"`); numeric fields cannot.
  A file-bound variable means its bound file when used as exactly `transfer.file: "${NAME}"`, and its value elsewhere.
  Undefined variable, or invalid after substitution (e.g. numeric compare against non-number) → config rejected.
  Use one when a value is needed in several places, e.g. target CRC in `condition.expected` AND as `transfer.file`
  (user tags the firmware file with its CRC; variable `{"value":"0x1234","fileBy":"tag"}`).
- Static variables: add `"static": true` to an object variable (e.g. `"COUNT": {"value": "0", "static": true}`): not reset when a flow starts; `set` / `saveAs` updates the stored value, shared by all flows and kept across restarts. Use it for counters and cross-flow state.
- Flow run inputs: store current values in `variables`, and add e.g. `"runInputs": {"CRC_FOLDER": {"choicesScript": "return ctx.files.folders();"}}` to a flow to prompt when starting it. Each key must name an existing global variable. The script returns values or `{label, value}` objects and can read `ctx.var(name)`, `ctx.files.folders()`, and `ctx.checksumModels()`. Use a script instead of `choices`, `choicesFrom`, or numeric bounds. Set `"allowCustom": true` to allow typing a value. An empty `runInputs` object uses stored global values directly.
- `send`: prefer `data`; `command` refers to ids you don't know — keep existing ones, never invent.
- `channelSend`: `{"type":"channelSend","action":"start"|"stop"|"once"}` controls a channel-send configuration saved from the channel list; add `"profile": "<id>"` to pick a named configuration (omit for the default one). It requires an open physical connection. A flow-started stream keeps running after the flow finishes successfully; it stops on a `stop` step, manual stop, disconnect, or when the flow fails / times out / is cancelled. A one-step `start` flow is enough (e.g. rule "temp > 80" starts it, another rule starts a one-step `stop` flow). Do not create a tight loop of `once` steps.
- `log`: optional `"level"` colors the console line: `"success"` (green), `"error"` (red), `"warning"` (orange), `"blue"`, `"cyan"`, `"purple"`, `"pink"`, `"gray"`, or `"#rrggbb"`. Use success/error for pass/fail results.
- `wait`: either `match` or `extract`+`condition`, or `bytes` for binary replies: hex bytes, `??` = any byte, `|` = alternatives,
  `${NAME:type}` decodes those bytes into a runtime variable (e.g. `"bytes":"79 | 1F"`, `"AA 55 ${SPEED:i16le*10} ??"`).
  The matched bytes become the last waited line as `"AA 55 01 00"` (then `if` with `"expected":"79"`). `if`: `extract`+`condition` only.
- `send` with `"format":"hex"`: `${NAME:type}` encodes a variable's number — types `u8 i8 u16 i16 u32 i32 f32 f64`,
  multi-byte + `le`/`be` (default `le`), optional `*n /n +n -n`; e.g. `"data":"AA 55 ${SPEED:i16le*10}"`.
- `sound`: plays a notification and continues immediately (never waits). Typical: last step before `return`,
  `done` on success, `error` on failure.
- `transfer`: ALWAYS write `"transfer": {"protocol": ...}` (the file area holds no transfer settings; ask the user which
  protocol the device's bootloader uses if unknown). XMODEM/YMODEM wait for the receiver's 'C' themselves
  (`handshakeTimeoutMs`, default 30000) — send the menu key, then `transfer` directly.
  `file` lookup: name, then tag (one tag belongs to one file); folders don't matter.
  Flashing: `"protocol":"stm32isp"` (STM32 system bootloader over serial, 8E1, BOOT0 high; fields address/erase/verify/go)
  or `"protocol":"programmer"` (external tool, no connection needed; `tool` jlink|stlink|openocd|dfu|custom, `device`,
  `interface`, `speedKHz`, `address`, `erase`, `verify`, `go`, custom `arguments` with `${file}` `${address}`).
- `extract.after_keyword` with `position`: count from 1 right after the keyword; spaces and ':' COUNT.
  Line `INV Flash CRC    :0xb76a` (4 spaces): pos 1-4 spaces, 5 ':', 6.. "0xb76a"
  → `{"mode":"after_keyword","keyword":"INV Flash CRC","position":6,"length":6}`. Ask for verbatim device output if unsure.
- `condition.compare`: use `"number"` for hex CRCs (0x1234 == 0X1234). Numbers: decimal, `0x..`, `0b..`.
- Rule `consecutive`: counts only lines where extract finds a value; a found-but-failing line resets the count.
- Rule `rising`: fires once when the condition goes from false to true (`n` = consecutive matches needed, debounce); stays quiet while it remains true; re-arms after it becomes false. Use it for alarms ("temp > 80" → handle once).
- Flows started by a rule get `${TRIGGER_LINE}` (the triggering line, or "温度 = 85" for channel rules) and `${TRIGGER_VALUE}` (the extracted value). Empty for manual / onConnect runs. Use them to reply to what the device sent: rule `extract` picks the value, flow sends `"ACK ${TRIGGER_VALUE}"`.
- `set` with `"calc": true`: `value` is a JavaScript expression; variables by bare name (`N + 1`), `ch("name")` = channel's latest value; result stored as text (numbers, `true`/`false`). Without `calc`, `"${N}+1"` is literal text.
- Functions (waveform JavaScript) read automation variables with `ctx.var("NAME")` (latest run's value, else the configured initial value) — e.g. a flow `set`s THRESHOLD and the function uses it.
- Top-level `onConnect: {"flow": "<id>", "delayMs": 500}` runs a flow every time a real device connection opens (not CSV / replay).
- `extract.channel` (`{"mode":"channel","channel":"温度"}`): reads a waveform channel's numeric value instead of a text line.
  Rules and `wait` check it once per data frame (frames where the channel has no value are ignored; `consecutive` counts frames);
  `if` / `until` use the channel's latest value. Use it when the device sends the value only as channel data, not as text.
- Flow ids ASCII; `call` must not form cycles; depth <= 16.

## Example (CRC check → flash via XMODEM-1K; files tagged with their CRC)
Device prints on boot: `Inverter Driver`, `INV Flash CRC    :0xb76a`, …, last menu line `3.EEPROM Upgrade       (e)`; key `f` = flash upgrade.
```json velix
{
  "manualSend": "ask",
  "variables": {"FLASH_TARGET": {"value": "0x1234", "fileBy": "tag"}},
  "flows": [
    {"id": "BootCheck", "name": "上电检查", "steps": [
      {"type": "wait", "id": "crc line",
       "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC", "position": 6, "length": 6},
       "condition": {"op": "exists"}, "timeoutMs": 2000},
      {"type": "if",
       "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC", "position": 6, "length": 6},
       "condition": {"op": "!=", "expected": "${FLASH_TARGET}", "compare": "number"},
       "then": [
         {"type": "wait", "id": "menu printed", "match": "EEPROM Upgrade", "timeoutMs": 2000},
         {"type": "send", "data": "f", "lineEnding": ""},
         {"type": "transfer", "file": "${FLASH_TARGET}", "transfer": {"protocol": "xmodem1k"}},
         {"type": "wait", "id": "reprinted crc",
          "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC", "position": 6, "length": 6},
          "condition": {"op": "==", "expected": "${FLASH_TARGET}", "compare": "number"}, "timeoutMs": 15000},
         {"type": "wait", "id": "swallow reprinted menu", "match": "EEPROM Upgrade", "timeoutMs": 2000},
         {"type": "log", "message": "已升级到 ${FLASH_TARGET}"}
       ]}
    ]}
  ],
  "rules": [
    {"id": "OnBoot", "name": "上电", "condition": {"op": "contains", "expected": "Inverter Driver"}, "startFlow": "BootCheck"}
  ]
}
```
