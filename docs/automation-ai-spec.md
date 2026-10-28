# Velix automation config — spec for LLMs

Task: output ONE complete JSON config (the top-level object below) that implements the user's request.
Rules: use only fields listed here; never invent fields; all `id`s unique; comments only as whole lines starting with `//`;
the user's language may be Chinese — keep `name`/`message` in the user's language.
Notation: `field: type = default — meaning`. `!` = required.

## Runtime model (read first)
- Device output is split into lines at `\n`, `\r\n` or lone `\r`; text without newline becomes a line after 100 ms idle.
- Rules check every line; a match starts a flow. Only ONE flow runs at a time; while it runs, rules are ignored (not queued).
  To skip a re-print (e.g. device reboots after flashing), keep the flow running through it (wait for that output).
- Steps run top to bottom. `wait` sees only lines arriving AFTER it starts (the rule-trigger line is not seen).
- `if` tests the line captured by the most recent `wait` (pattern: `wait` for the line, then `if` with the same `extract`).
- `return` ends the current flow (inside `call`: ends only the subflow). Failure (timeout, failed subflow, `return fail`) stops the flow.

## Top level
```
manualSend: "ask"|"allow" = "ask" — user's manual sends while a flow runs: confirm first / send directly
variables: {NAME: string|number | {value!: string|number, fileBy?: "tag"|"name"}} — see Variables
flows!: Flow[]
rules: Rule[]
```

## Variables
- NAME: `[A-Za-z_][A-Za-z0-9_]*`. Any JSON string anywhere in flows/rules may contain `${NAME}`; replaced before running
  (substring OK: `"SET ${N}"`). Numeric fields (`timeoutMs`, `retries`, …) cannot use variables.
- Undefined variable, or invalid after substitution (e.g. numeric compare against non-number) → config rejected.
- Use a variable when one value is needed in several places, e.g. target CRC used in `condition.expected` AND as `transfer.file`
  (user tags the firmware file with its CRC). `fileBy` on the variable applies to any `transfer` whose `file` is exactly `"${NAME}"`.

## Flow
```
id!: string — ASCII, referenced by rule.startFlow / call.flow
name: string = id
steps!: Step[]
```

## Step (common: `type!`, `id?: string` = label shown in logs)
```
send:     data!: string; format: "text"|"hex" = "text" (hex: "AA 55 01" / "0xAA,0x55", sent raw, no line ending);
          lineEnding: string = "\r\n" (single-letter menu keys usually need "")
          (command: string = id in the user's command list — DO NOT use, you don't know the ids)
wait:     match: string — shorthand: whole line contains it (case-sensitive)  |  extract + condition!
          timeoutMs: int>0 = 1000; retries: int>=0 = 0; resend: bool = false (resend last `send` before each retry);
          onTimeout: "fail"|"continue" = "fail"
delay:    ms!: int>=0 — lines received meanwhile are ignored
if:       extract + condition! (no `match`); then: Step[] = []; else: Step[] = []  (nesting allowed)
log:      message: string
return:   result: "success"|"fail" = "success"; message: string
call:     flow!: flow id; onFail: "fail"|"continue" = "fail" — no cycles, depth <= 16
transfer: file!: string — name or tag of a file in the user's file area (lookup: name, then tag; or a variable)
          fileBy: "name"|"tag" — restrict lookup; omitted = both (or the variable's fileBy)
          transfer: {protocol: "ymodem"|"xmodem"|"xmodem1k"|"raw" = "ymodem"; handshakeTimeoutMs = 30000;
                     chunkSize = 256 (raw); intervalMs = 10 (raw)} — omitted = the file's own setting
          onFail: "fail"|"continue" = "fail"
          XMODEM/YMODEM wait for the receiver's 'C' themselves: send the menu key, then `transfer` directly.
```

## extract (default `{"mode":"whole_line"}`)
```
whole_line
after_keyword: keyword!; position: int (1-based, counted right after keyword; spaces and ':' COUNT as positions);
               length: int = -1 (to end). position omitted/0 = legacy: skip spaces + one ':'/'='/'：', take rest
split:  delimiter!; index: int (0-based; negative from end), trimmed
fixed:  offset: int (0-based from line start); length = -1
regex:  pattern! — group 1 if present, else whole match (JSON-escape backslashes: "(\\d+)")
json:   path! — line is JSON, e.g. "inv.crc", "list.0"
any mode: caseSensitive: bool = true
```
Counting example: line `INV Flash CRC    :0xb76a` (4 spaces) → after keyword: pos 1-4 spaces, 5 ':', 6.. "0xb76a"
→ `{"mode":"after_keyword","keyword":"INV Flash CRC","position":6,"length":6}`. Ask for the exact device output if unsure.

## condition
```
op!: "=="|"!="|"contains"|"not_contains"|">"|"<"|">="|"<="|"exists"|"not_exists"|"regex"
expected: string|number — required except exists/not_exists
compare: "number"|"text" — default: number for > < >= <=, text otherwise. Use "number" for hex CRCs (0x1234 == 0X1234)
caseSensitive: bool = true (text compare / contains / regex)
numbers: decimal (1.5, -3, 1e3), hex 0x.., binary 0b..
```

## Rule
```
id!; name; enabled: bool = true; extract; condition!; startFlow!: flow id
trigger: {mode: "every"|"once"|"count"|"consecutive" = "every"; n: int = 1 (count/consecutive);
          once: bool = false (fire once until reconnect; "mode":"once" = every+once); delayMs: int = 0 (wait before starting flow)}
consecutive: counts only lines where extract finds a value; a found-but-failing line resets the count.
```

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
