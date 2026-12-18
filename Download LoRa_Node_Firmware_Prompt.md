# Prompt: LoRa-E5 Mini Mesh Node Firmware

## Task
Generate a complete, copy-paste-ready PlatformIO Arduino project (`platformio.ini` and `src/main.cpp`) reproducing the **current Floor5 firmware** for the Seeed Studio LoRa-E5 Mini (STM32WLE5). Use **RadioLib 8.0.0**, **ArduinoJson 7.4.3**, and STM32 Arduino `HardwareTimer`. Program directly via ST-Link V2, not AT commands or LoRaWAN.

## Hardware and configuration
- `NODE_NAME="floor5"`, `LORA_POWER=14`
- Relay on `D9`, active HIGH, initialize OFF.
- Pulse command: `{"to":"floor5","id":123,"cmd":"pulse","relay":1,"duration":0.25}`; duration in seconds, valid **0.1–60.0**.
- `MAX_LORA_PACKET=240`.
- Radio: `STM32WLx radio = new STM32WLx_Module();`; RF switch pins `PA4`, `PA5`, remaining `RADIOLIB_NC`; modes: IDLE LOW/LOW, RX HIGH/LOW, TX_LP LOW/HIGH, TX_HP LOW/HIGH, ending with `END_OF_MODE_TABLE`.
- `ConfigLoRa_t config = {};` frequency `RADIOLIB_UNIT_KILO(868400)`, bandwidth `RADIOLIB_UNIT_KILO(125)`, SF7, codingRate 5, syncWord `0x12`, power 14, preambleLength 8; `radio.tcxoVoltage = RadioLibTCXOVoltage_t::Voltage1V7`, `radio.useRegulatorLDO = false`; `radio.begin(config)`.

## Relay timing
Use `HardwareTimer *relayTimer = new HardwareTimer(TIM2)` and `MICROSEC_FORMAT`. Before each pulse pause timer, detach interrupt, set overflow, reset counter, refresh, clear `TIM_FLAG_UPDATE`, attach ISR, turn relay ON and resume. ISR turns relay OFF, clears `relayActive`, sets `relayTimerExpired`, pauses timer. Main loop logs expiration. Do not use `delay()` or `millis()` to time the relay pulse.

## Command processing and cache
- Parse JSON, validate ID, destination, command `pulse`, relay `1`, finite duration.
- Execute only when `to == NODE_NAME`; other destinations must not activate relay.
- Cache size **32**, timeout **15000 ms**, cleanup every **5000 ms**; key `(id, origin, type)` with default origin `bridge`.
- Each `CacheEntry` has `used`, `id`, `origin`, `type`, `lastSeen`, `executed`, `ackSeen`, `pendingForward`, `forwarded`, `lastForwardAt`, `forwardDue`, `pendingPayload`, `savedAck`.
- Prevent duplicate relay execution while cached; resend saved ACK for duplicates. Do not silently extend cache lifetime.

## Mesh forwarding and retries
- `ENABLE_REPEATER=true`, `MAX_HOPS=5`.
- If no `path`, initialize to `[origin]`. Reject loops if node already in path. For a foreign destination, append own node name and increment `hops` on retransmission.
- Random forwarding delay **150–350 ms**, seed with `randomSeed(micros())`, schedule via `millis()`.
- Repeater retry minimum **3000 ms** since last successful forward; permit bridge retries with the same ID, provided no ACK has been seen and no forward is pending. `scheduleForward()` enforces the minimum. In `processCommand()` use:

```cpp
if (!entry->ackSeen && !entry->pendingForward) {
    scheduleForward(entry, original);
} else {
    Serial.println("[MESH] Command already acknowledged or pending");
}
```

- On successful forwarding set `entry->forwarded=true`, `entry->lastForwardAt=millis()`, clear pending payload.
- Example forwarded packet: `{"to":"floor1","id":123,"cmd":"pulse","relay":1,"duration":0.25,"path":["bridge","floor5"],"hops":1}`.

## ACKs
- On valid local command, start relay, mark executed, create/save/send ACK immediately.
- ACK example: `{"type":"ack","id":123,"from":"floor5","to":"bridge","origin":"bridge","status":"accepted","path":["bridge","floor5"],"ackPos":0}`.
- Preserve complete reverse path in LoRa ACKs; only `path[ackPos]` forwards, decrement `ackPos`; cache prevents duplicate ACK forwarding. Matching ACK cancels pending command forwarding. Reproduce current behavior, including its limitations.

## Heartbeat, serial, main loop
- Send `{"type":"heartbeat","node":"floor5","status":"online"}` after radio initialization and every **43200000 ms (12 h)**. Log received heartbeats but do not repeat them.
- Serial **115200**, newline-terminated JSON transmission, maximum 240 characters; log RX payload, RSSI, SNR, relay, ACK, forwarding, retries, heartbeat.
- Main loop order: serial input; `radio.receive(received,0,1000)`; scheduled forwards; cache cleanup; relay timer diagnostic; heartbeat. Receive is bounded blocking, so actual forwarding may exceed 350 ms.

## Deliverables and constraints
Produce **complete** `platformio.ini` and `src/main.cpp`, no pseudocode or omitted functions. Keep the JSON protocol, radio settings, TIM2 relay timing, and existing behavior. No Wi-Fi, MQTT, AT commands, or LoRaWAN on the node. Direct Floor5 ACK and three Floor5 forwards for nonexistent Floor1 were observed; multi-hop ACK has **not** been tested. The original `platformio.ini` was not supplied, so identify any board/build settings that require verification against the working project.
