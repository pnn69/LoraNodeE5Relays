# LoRaBridge Node
## Seeed LoRa-E5 Mini – LoRa Relay Node

The LoRaBridge Node is a remote relay controller based on the Seeed LoRa-E5 Mini development board.

It communicates wirelessly with the LoRaBridge ESP8266 gateway using LoRa at 868.4 MHz.

The node receives JSON commands, processes relay operations, and sends acknowledgements back to the gateway. It also includes duplicate command protection and repeater functionality intended to support a multi-node LoRa network.

The node is designed to operate without Wi-Fi or a direct MQTT connection. All communication with the home automation system takes place through the LoRaBridge gateway.

This README describes the node hardware, software architecture, radio configuration, command protocol, relay operation, hardware timer, acknowledgement system, duplicate protection, message cache, and repeater functionality.

---

# 1. System overview

The node is part of the LoRaBridge wireless communication system.

Its primary responsibility is to receive commands from the gateway and execute them locally.

The node can also transmit information back to the gateway, including acknowledgements and telemetry.

## 1.1 Communication architecture

```text
              HOME ASSISTANT
                    |
                    |
                   MQTT
                    |
                    v
             +-------------+
             | MQTT BROKER |
             +-------------+
                    |
                  Wi-Fi
                    |
                    v
             +-------------+
             | LoRaBridge  |
             |  ESP8266    |
             +-------------+
                    |
                    |
                 LoRa
                868.4 MHz
                    |
                    v
          +-------------------+
          |   LoRa-E5 Mini    |
          |                   |
          |   STM32WL MCU     |
          |   LoRa Radio      |
          |   Command Parser  |
          |   ACK Management  |
          |   Message Cache   |
          |                   |
          +-------------------+
                    |
                    |
                 GPIO D9
                    |
                    v
              RELAY DRIVER
                    |
                    v
                RELAY / LOAD
```

The gateway handles all MQTT communication. The node only needs to communicate over LoRa.

## 1.2 Main responsibilities

The node is responsible for:

- Initialising the STM32WL LoRa radio.
- Configuring the RF switch.
- Listening for incoming LoRa messages.
- Receiving JSON command packets.
- Identifying commands addressed to itself.
- Validating command parameters.
- Operating the relay.
- Controlling pulse duration using a hardware timer.
- Generating acknowledgements.
- Preventing duplicate command execution.
- Repeating previously generated ACKs when duplicate commands arrive.
- Supporting repeater forwarding for other nodes.
- Managing message IDs and cache expiry.

---

# 2. Hardware

## 2.1 Main hardware

The node uses:

- Seeed LoRa-E5 Mini development board.
- STM32WL microcontroller.
- Integrated LoRa radio.
- Relay driver or relay module.
- External relay and connected load, where required.

The STM32WL combines the microcontroller and LoRa radio functionality in one device.

This means the node does not need a separate RFM95 module.

## 2.2 Relay connection

The current relay output is configured as:

```cpp
#define RELAY_PIN D9

#define RELAY_ON_LEVEL HIGH
#define RELAY_OFF_LEVEL LOW
```

The relay output is initialised in the OFF state:

```cpp
pinMode(RELAY_PIN, OUTPUT);
digitalWrite(RELAY_PIN, RELAY_OFF_LEVEL);
```

This ensures the firmware starts with the relay deactivated.

The relay should be connected through an appropriate driver or relay module. The GPIO must not directly drive a relay coil unless the hardware is specifically designed for that purpose.

The relay's electrical isolation, voltage rating, current rating, and protection circuitry must be appropriate for the connected load.

---

# 3. Software architecture

The node firmware is developed using PlatformIO and the Arduino framework.

The main libraries are:

| Library | Purpose |
|---|---|
| RadioLib | LoRa radio communication |
| ArduinoJson | JSON parsing and generation |
| STM32 Arduino framework | GPIO and hardware timer support |

The firmware is written in C++.

## 3.1 PlatformIO configuration

The current PlatformIO environment is:

```ini
[env:lora_e5_mini]
platform = ststm32
board = lora_e5_mini
framework = arduino

upload_protocol = stlink

monitor_port = COM20
monitor_speed = 115200

monitor_filters =
monitor_eol = LF

lib_deps =
    jgromes/RadioLib
    bblanchon/ArduinoJson@^7.0.0
```

The firmware is compiled for the `lora_e5_mini` board.

ST-Link is used for uploading firmware.

The serial monitor operates at 115200 baud.

## 3.2 Node identity

Every node has a unique name.

The current node is configured as:

```cpp
#define NODE_NAME "floor5"
```

This name identifies the device in the LoRa network.

Commands are addressed using this name.

For example:

```json
{
  "to": "floor5"
}
```

A node should never share its identity with another node in the same network.

When additional nodes are installed, each should receive a unique name.

Examples:

```cpp
#define NODE_NAME "floor1"
#define NODE_NAME "floor2"
#define NODE_NAME "floor5"
```

---

# 4. LoRa radio configuration

The node uses the STM32WL integrated LoRa transceiver through RadioLib.

The radio is configured to communicate with the ESP8266 gateway using the same LoRa settings.

## 4.1 Radio parameters

| Parameter | Value |
|---|---|
| Frequency | 868.4 MHz |
| Bandwidth | 125 kHz |
| Spreading factor | SF7 |
| Coding rate | 4/5 |
| Sync word | 0x12 |
| TX power | 14 dBm |
| Preamble length | 8 symbols |

The gateway and node must use matching settings.

## 4.2 Radio initialisation

The node uses the STM32WL radio interface:

```cpp
STM32WLx radio = new STM32WLx_Module();
```

The STM32WL requires the RF switch to be configured correctly.

The current RF switch pin configuration is:

```cpp
radio.setRfSwitchPins(
    PA4,
    PA5,
    RADIOLIB_NC,
    RADIOLIB_NC,
    RADIOLIB_NC
);
```

The RF switch modes are:

```cpp
{
    STM32WLx::MODE_IDLE,
    {LOW, LOW}
},
{
    STM32WLx::MODE_RX,
    {HIGH, LOW}
},
{
    STM32WLx::MODE_TX_LP,
    {LOW, HIGH}
},
{
    STM32WLx::MODE_TX_HP,
    {LOW, HIGH}
}
```

These settings control the RF switch when the radio enters different operating modes.

They are important because the STM32WL must route its radio signal correctly for transmission and reception.

## 4.3 TCXO configuration

The node uses:

```cpp
TCXO Voltage = 1.7 V
useRegulatorLDO = false
```

These settings are part of the current known-good STM32WL radio configuration.

They should remain consistent with the working hardware setup.

---

# 5. Message format

The node communicates using JSON packets.

JSON makes the communication protocol readable and allows additional fields to be added in future firmware versions.

The node supports commands containing fields such as:

- Destination.
- Command ID.
- Command type.
- Relay number.
- Pulse duration.

## 5.1 Example command

A command from the gateway to the node looks like this:

```json
{
  "to": "floor5",
  "id": 123,
  "cmd": "pulse",
  "relay": 1,
  "duration": 0.5
}
```

The fields are:

| Field | Description |
|---|---|
| `to` | Destination node |
| `id` | Unique command identifier |
| `cmd` | Command type |
| `relay` | Relay number |
| `duration` | Pulse duration in seconds |

The node checks the destination before executing the command.

A command addressed to another node must not operate the local relay.

## 5.2 JSON packet size

The current maximum LoRa packet size is:

```cpp
#define MAX_LORA_PACKET 240
```

The node uses this limit when handling incoming messages.

Keeping packets reasonably small reduces transmission time and makes the communication protocol easier to manage.

---

# 6. Command processing

When the node receives a LoRa packet, it passes the message to the command-processing logic.

The processing sequence is:

1. Receive the LoRa packet.
2. Parse the JSON.
3. Identify the message type.
4. Check the destination.
5. Extract the command ID.
6. Check the duplicate message cache.
7. Validate the command and its parameters.
8. Execute the requested operation.
9. Generate an acknowledgement.
10. Store the acknowledgement in the message cache.
11. Transmit the ACK to the gateway.

The node distinguishes between commands addressed to itself and messages intended for other nodes.

Messages that are not addressed to the local node may be handled by the repeater logic when enabled.

## 6.1 Command validation

The node should validate all command fields before operating the relay.

Important checks include:

- A valid destination.
- A valid command ID.
- A supported command type.
- A valid relay number.
- A valid pulse duration.
- A duration within the permitted maximum.

The current maximum pulse duration is:

```cpp
#define MAX_PULSE_SECONDS 60.0f
```

This prevents a command from requesting an excessively long pulse.

Invalid commands should not activate the relay.

---

# 7. Relay control

The current firmware supports timed relay activation.

The relay is controlled through GPIO D9.

## 7.1 Pulse command

The command:

```json
{
  "to": "floor5",
  "id": 123,
  "cmd": "pulse",
  "relay": 1,
  "duration": 0.5
}
```

requests that relay 1 is activated for half a second.

The node converts the duration into microseconds.

```cpp
uint32_t durationUs =
    (uint32_t)(durationSeconds * 1000000.0f + 0.5f);
```

This allows fractional-second durations.

Examples:

| Duration | Relay activation |
|---|---|
| 0.1 | 100 ms |
| 0.25 | 250 ms |
| 0.5 | 500 ms |
| 1.0 | 1 second |
| 5.0 | 5 seconds |
| 10.0 | 10 seconds |

The conversion rounds to the nearest microsecond.

## 7.2 Relay hardware timer

The node uses the STM32 hardware timer TIM2 to control the relay pulse duration.

This is an important part of the current implementation.

Instead of using a blocking delay to keep the relay activated, the firmware configures a hardware timer.

The timer automatically switches the relay off when the requested duration expires.

The timer declarations are:

```cpp
HardwareTimer *relayTimer = nullptr;

volatile bool relayActive = false;
volatile bool relayTimerExpired = false;
```

The timer interrupt is:

```cpp
void relayTimerISR()
{
    digitalWrite(RELAY_PIN, RELAY_OFF_LEVEL);

    relayActive = false;
    relayTimerExpired = true;

    relayTimer->pause();
}
```

The interrupt performs the following operations:

1. Switches the relay OFF.
2. Updates the relay state.
3. Sets the timer-expired flag.
4. Pauses the timer.

## 7.3 Timer initialisation

The timer is configured during startup:

```cpp
pinMode(RELAY_PIN, OUTPUT);
digitalWrite(RELAY_PIN, RELAY_OFF_LEVEL);

relayTimer = new HardwareTimer(TIM2);

relayTimer->pause();
relayTimer->setInterruptPriority(0, 0);
```

The relay is explicitly switched off before the timer is used.

## 7.4 Starting a relay pulse

When a valid pulse command is accepted, the timer is configured with the requested duration.

The current implementation uses:

```cpp
relayTimer->pause();
relayTimer->detachInterrupt();

relayTimer->setOverflow(durationUs, MICROSEC_FORMAT);

relayTimer->setCount(0);
relayTimer->refresh();

__HAL_TIM_CLEAR_FLAG(
    relayTimer->getHandle(),
    TIM_FLAG_UPDATE
);

relayTimer->attachInterrupt(relayTimerISR);

relayTimerExpired = false;
relayActive = true;

digitalWrite(RELAY_PIN, RELAY_ON_LEVEL);

relayTimer->resume();
```

This sequence ensures that:

- The previous timer operation is stopped.
- The previous interrupt is detached.
- The new pulse duration is configured.
- The timer counter is reset.
- The timer interrupt is attached.
- The relay is activated.
- The timer starts counting.

When the timer expires, the relay is switched off automatically.

## 7.5 Why use a hardware timer?

A blocking delay would prevent the firmware from performing other tasks while the relay is activated.

For example, a five-second blocking delay could prevent normal message processing during that period.

Using TIM2 allows the relay pulse to run independently of the normal application loop.

This is particularly useful in a LoRa node because the device may need to handle incoming messages, acknowledgements, and repeater operations while a relay pulse is active.

**Important:** The TIM2 relay timer implementation is a known-good part of the current firmware and should not be changed without a specific reason.

---

# 8. Acknowledgement system

The node sends an ACK after accepting a command and starting the requested relay operation.

This allows the gateway to determine whether the destination node received and accepted the command.

The ACK is transmitted directly over LoRa.

The gateway subsequently publishes the received ACK to MQTT.

## 8.1 ACK format

A typical acknowledgement is:

```json
{
  "type": "ack",
  "id": 123,
  "from": "floor5",
  "to": "bridge",
  "origin": "bridge",
  "status": "accepted",
  "path": [
    "bridge",
    "floor5"
  ],
  "ackPos": 0
}
```

The fields are:

| Field | Description |
|---|---|
| `type` | Identifies the packet as an ACK |
| `id` | Original command ID |
| `from` | Node sending the ACK |
| `to` | ACK destination |
| `origin` | Original command sender |
| `status` | Command acceptance status |
| `path` | Route information |
| `ackPos` | Position used by ACK routing |

## 8.2 When is the ACK transmitted?

The current implementation uses an acceptance ACK.

The node sends the ACK after:

1. Receiving the command.
2. Validating it.
3. Confirming it has not already been processed.
4. Starting the relay operation.

The ACK does not wait for the relay pulse to finish.

For example, if the node receives a five-second pulse command, it sends the ACK shortly after the relay starts, not after five seconds.

This allows the gateway to stop retrying quickly.

It is important to understand that:

**An accepted ACK confirms that the node accepted and started the operation. It does not confirm that the relay completed its pulse or that the external equipment physically operated.**

A separate completion message could be introduced in a future version if required.

## 8.3 ACK retransmission

If the node receives the same command again, it can retransmit the saved ACK.

This is necessary because the original ACK might have been lost even though the relay operation was successful.

The node can therefore acknowledge the gateway's retry without executing the physical operation again.

---

# 9. Duplicate command protection

Duplicate protection is one of the most important parts of the node firmware.

The gateway may retransmit commands when it does not receive an ACK.

A node must therefore distinguish between a new command and a command that it has already processed.

Without duplicate protection, a retransmitted pulse command could activate the relay multiple times.

## 9.1 Message cache

The node stores recently processed message IDs in a message cache.

The current settings are:

```cpp
#define MESSAGE_CACHE_SIZE 32

#define MESSAGE_CACHE_TIMEOUT 15000UL

#define CACHE_CLEANUP_INTERVAL 5000UL
```

This means:

| Setting | Value |
|---|---|
| Maximum cache entries | 32 |
| Cache entry lifetime | 15 seconds |
| Cleanup interval | 5 seconds |

The cache stores information about processed commands and their corresponding acknowledgements.

## 9.2 Processing a new command

Suppose the node receives:

```json
{
  "to": "floor5",
  "id": 123,
  "cmd": "pulse",
  "relay": 1,
  "duration": 0.5
}
```

The node checks whether ID `123` is already present in the cache.

If it is not present:

1. The command is validated.
2. The relay is activated.
3. An ACK is generated.
4. The command ID and ACK are stored.
5. The ACK is transmitted.

## 9.3 Processing a duplicate command

Suppose the gateway retransmits the same packet.

The node finds ID `123` in its cache.

It recognises the packet as a duplicate.

The node then:

- Does not activate the relay again.
- Does not repeat the original operation.
- Retrieves the previously stored ACK.
- Transmits the saved ACK again.

This provides protection against duplicate execution caused by lost acknowledgements.

## 9.4 Cache expiry

Cache entries expire after 15 seconds.

The cleanup process periodically removes expired entries.

After an entry expires, the same ID can be accepted again.

For this reason, the gateway should generate unique command IDs and avoid reusing IDs while they could still be present in the node's cache.

The cache has a finite capacity of 32 entries. Its replacement policy also matters: if an entry is evicted before expiry, the node may no longer recognise that command as a duplicate.

The cache is temporary and should not be considered permanent command history.

---

# 10. Repeater functionality

The node firmware includes support for forwarding commands intended for other nodes.

This allows the LoRa network to extend beyond the direct radio range of the gateway.

The repeater functionality is controlled by:

```cpp
#define ENABLE_REPEATER true
```

The current repeater settings are:

```cpp
#define REPEATER_WAIT_MS 2000UL

#define MAX_HOPS 5
```

## 10.1 Why repeaters are useful

LoRa communication range depends on factors such as:

- Building construction.
- Walls and floors.
- Antenna placement.
- Interference.
- Antenna orientation.
- Local radio conditions.

A node may be unable to communicate directly with the gateway.

An intermediate node can potentially forward messages and extend the communication network.

## 10.2 Repeater operation

Consider the following network:

```text
         LoRaBridge
              |
              |
           floor1
              |
              |
           floor5
              |
              |
            Relay
```

Suppose the gateway wants to send a command to `floor5`.

The intended operation is:

1. The gateway transmits a command addressed to `floor5`.
2. `floor1` receives the packet.
3. `floor1` recognises that the command is not addressed to itself.
4. `floor1` waits for the repeater delay.
5. If no acknowledgement is received during the waiting period, the node may forward the command.
6. `floor5` receives the forwarded packet.
7. `floor5` processes the command and activates its relay.
8. `floor5` sends an ACK.
9. Intermediate nodes can forward the ACK back towards the gateway.

## 10.3 Repeater waiting period

The current setting is:

```cpp
#define REPEATER_WAIT_MS 2000UL
```

The waiting period provides time for the destination to respond before an intermediate node forwards the message.

This helps avoid unnecessary forwarding when the destination can communicate directly.

## 10.4 Maximum hop count

The current maximum hop count is:

```cpp
#define MAX_HOPS 5
```

The hop limit prevents a message from circulating indefinitely.

Each forwarding operation must respect the configured maximum.

A message that has reached the hop limit should not be forwarded further.

## 10.5 ACK routing

The ACK contains route information that can be used to return the response to the original gateway.

For example:

```json
{
  "type": "ack",
  "id": 123,
  "from": "floor5",
  "to": "bridge",
  "path": [
    "bridge",
    "floor1",
    "floor5"
  ],
  "ackPos": 0
}
```

The route information is intended to allow intermediate nodes to determine where the ACK should be forwarded.

The ACK should travel back through the nodes that participated in forwarding the original command.

## 10.6 Repeater limitations

Repeater operation and multi-hop ACK routing have been implemented in the node firmware design, but they have not yet been fully validated using multiple physical nodes.

The current single-node test setup cannot prove that forwarding works correctly across several radio links.

Additional testing is required for:

- Forwarding delays.
- Duplicate forwarding prevention.
- ACK route handling.
- Hop-limit enforcement.
- Simultaneous transmissions.
- Packet collisions.
- Lost forwarding acknowledgements.
- Routing loops.

The repeater should be considered a feature requiring multi-node validation before production use.

---

# 11. Radio reception and transmission

## 11.1 Receiving messages

The node listens for incoming LoRa packets.

The current receive implementation uses:

```cpp
void receiveJSON()
{
    String received;

    int state = radio.receive(
        received,
        MAX_LORA_PACKET
    );

    if (state == RADIOLIB_ERR_NONE) {
        Serial.println("[RX] Payload:");
        Serial.println(received);

        processCommand(received);
    }
}
```

The second argument is the maximum receive length, not a timeout.

The receive operation is blocking until a packet is received or the radio operation returns an error.

The node then passes the received JSON to the command-processing function.

## 11.2 Transmitting messages

The node uses RadioLib to transmit JSON strings.

The current helper accepts a `String` by value:

```cpp
sendJSON(String json)
```

This is intentional because the RadioLib 8 `transmit()` interface requires a mutable `String` reference.

The helper should not be changed to a `const String&` unless the transmission implementation is also adjusted.

A successful transmission result means the radio completed the transmit operation.

It does not prove that the gateway received the packet.

The gateway's application-level ACK handling provides the response confirmation.

---

# 12. Message types

The node handles different types of JSON messages.

## 12.1 Command messages

Commands are sent from the gateway to a destination node.

Example:

```json
{
  "to": "floor5",
  "id": 123,
  "cmd": "pulse",
  "relay": 1,
  "duration": 0.5
}
```

## 12.2 ACK messages

ACK messages are sent from the destination node towards the gateway.

Example:

```json
{
  "type": "ack",
  "id": 123,
  "from": "floor5",
  "to": "bridge",
  "status": "accepted"
}
```

## 12.3 Telemetry messages

The node can also transmit telemetry.

For example:

```json
{
  "from": "floor5",
  "type": "button",
  "button": 1,
  "count": 5
}
```

The gateway forwards telemetry to:

```text
lorabridge/rx/floor5
```

This allows node-generated events to be integrated into Home Assistant.

---

# 13. Serial diagnostics

The node uses the serial interface for debugging.

The current serial speed is:

```text
115200 baud
```

Serial output can be used to inspect:

- Startup messages.
- Radio initialisation.
- Received LoRa packets.
- Parsed command information.
- Relay activation.
- Relay timer expiry.
- ACK transmission.
- Duplicate command detection.
- Cache cleanup.
- Repeater activity.
- Radio transmission errors.

Serial communication is intended for diagnostics and firmware development.

It is not used as the primary communication channel between the gateway and node.

---

# 14. Current configuration reference

The following settings represent the current node configuration.

| Setting | Value |
|---|---|
| Board | Seeed LoRa-E5 Mini |
| MCU | STM32WL |
| Node name | `floor5` |
| Relay pin | D9 |
| Relay ON level | HIGH |
| Relay OFF level | LOW |
| Maximum pulse duration | 60 seconds |
| Maximum LoRa packet | 240 bytes |
| LoRa frequency | 868.4 MHz |
| Bandwidth | 125 kHz |
| Spreading factor | SF7 |
| Coding rate | 4/5 |
| Sync word | 0x12 |
| TX power | 14 dBm |
| Preamble | 8 symbols |
| Repeater enabled | Yes |
| Message cache size | 32 |
| Message cache timeout | 15 seconds |
| Cache cleanup interval | 5 seconds |
| Repeater wait | 2 seconds |
| Maximum hops | 5 |
| Relay timer | TIM2 |

These settings should remain compatible with the gateway configuration.

---

# 15. Testing and verification

The node has been tested with a single LoRaBridge gateway.

The following tests have been completed.

## 15.1 Radio communication

The node successfully receives commands from the ESP8266 gateway.

The gateway and node communicate using the shared 868.4 MHz LoRa configuration.

## 15.2 Relay operation

The node successfully activates the relay after receiving a valid pulse command.

Several durations have been tested, including:

- 5 seconds.
- 1 second.
- 0.5 seconds.
- 0.1 seconds.

The TIM2 hardware timer has been verified to switch the relay off at the expected time.

## 15.3 ACK transmission

The node successfully transmits an ACK after accepting a command.

The gateway has successfully received the ACK.

Example gateway output:

```text
[RX] Payload:
{"type":"ack","id":123,"from":"floor5","to":"bridge","origin":"bridge","status":"accepted","path":["bridge","floor5"],"ackPos":0}
```

## 15.4 Duplicate command handling

The node has been tested with repeated commands using the same ID.

The first command activates the relay.

A repeated command with the same ID does not activate the relay again.

Instead, the node retransmits the saved ACK.

## 15.5 Cache expiry

The 15-second message cache expiry has been tested.

The node removes expired entries and allows an expired ID to be processed again.

## 15.6 Repeater testing

Actual repeater forwarding and multi-hop ACK routing still require testing with at least two physical LoRa-E5 Mini nodes.

The current one-node setup cannot validate the complete mesh path.

---

# 16. Known limitations

The current firmware has several limitations.

### 16.1 Single-node physical testing

Only direct communication with the gateway has been fully tested.

The multi-node mesh design still requires physical validation.

### 16.2 Temporary message cache

Duplicate protection lasts for 15 seconds under the current configuration.

It does not provide permanent protection against command ID reuse.

### 16.3 Finite cache capacity

The cache can hold 32 entries.

A cache replacement or eviction policy can affect duplicate protection if entries are removed before their expiry.

### 16.4 ACK acceptance rather than completion

The current ACK confirms command acceptance and relay activation.

It does not confirm the end of the relay pulse or the physical state of an external device.

### 16.5 Blocking reception

The current receive operation is blocking.

While the node is waiting for a LoRa packet, other application tasks may be delayed.

The hardware timer still controls the relay pulse independently.

### 16.6 Radio collisions

When several nodes transmit at the same time, packets may collide.

Repeater delays and additional collision-avoidance mechanisms need to be evaluated as the network grows.

### 16.7 Security

The current JSON protocol does not, by itself, authenticate commands.

A device within radio range that can transmit compatible packets may potentially send commands.

Message authentication and replay protection should be considered before deployment in security-sensitive applications.

---

# 17. Recommended testing procedure

When setting up a new node, use the following procedure.

## Step 1 – Compile and upload

Build the firmware in PlatformIO and upload it using ST-Link.

Confirm that the firmware starts successfully.

## Step 2 – Check startup

Open the serial monitor at 115200 baud.

Confirm:

- Serial initialisation.
- Radio initialisation.
- RF switch configuration.
- Relay output initialisation.
- TIM2 initialisation.
- Entry into the receive loop.

## Step 3 – Test direct communication

Send a command from the gateway:

```json
{
  "to": "floor5",
  "id": 3001,
  "cmd": "pulse",
  "relay": 1,
  "duration": 0.5
}
```

Confirm that the node receives the packet.

## Step 4 – Test relay operation

Confirm that:

- The relay switches ON.
- The relay remains ON for the requested duration.
- The timer switches the relay OFF automatically.
- The main program remains responsive.

## Step 5 – Test ACK

Confirm that the node sends an ACK.

Check that the gateway receives the correct command ID and node name.

## Step 6 – Test duplicate protection

Send the same command again with the same ID before the cache expires.

Confirm that:

- The relay does not activate again.
- The saved ACK is retransmitted.

## Step 7 – Test cache expiry

Wait longer than 15 seconds and send the same ID again in a controlled environment.

Confirm that the expired cache entry no longer blocks the command.

Remember that the relay may operate again.

## Step 8 – Test additional nodes

When another LoRa-E5 Mini is available:

- Give the second node a unique name.
- Confirm direct communication with the gateway.
- Place one node between the gateway and the destination.
- Test repeater forwarding.
- Test reverse ACK forwarding.
- Test duplicate protection across forwarded commands.
- Test the maximum hop count.
- Test multiple nodes transmitting close together.

---

# 18. Future development

The node firmware provides a foundation for a larger LoRa relay network.

Potential improvements include:

1. **Additional relay channels:** Support multiple independently controlled relays.
2. **Relay state reporting:** Report relay state changes to the gateway.
3. **Operation completion messages:** Send a separate message when a pulse has finished.
4. **Button inputs:** Support local buttons and transmit events to MQTT through the gateway.
5. **Node health reporting:** Periodically report uptime, supply voltage, and internal status.
6. **Battery monitoring:** Add battery voltage measurement for battery-powered nodes.
7. **Improved repeater routing:** Add route discovery and route maintenance.
8. **Collision avoidance:** Improve forwarding delays and transmission scheduling.
9. **Message authentication:** Authenticate commands and protect against forged messages.
10. **Persistent duplicate protection:** Consider storing command history if duplicate execution across resets becomes a concern.
11. **Configurable node settings:** Allow selected parameters to be configured remotely.
12. **Improved diagnostics:** Report RSSI, SNR, packet counters, and radio errors.

---

# 19. Conclusion

The LoRaBridge Node provides the remote relay-control functionality of the LoRaBridge system.

It uses the Seeed LoRa-E5 Mini and its integrated STM32WL radio to receive commands from the ESP8266 gateway.

The node processes JSON commands, operates the relay using a hardware timer, and sends an acknowledgement back to the gateway.

The acknowledgement and duplicate-protection mechanisms are designed to make command retries safer. If an ACK is lost and the gateway retransmits a command, the node can resend its saved ACK without executing the relay operation again.

The node also includes repeater and reverse ACK routing functionality intended to support a multi-node LoRa mesh network.

Direct gateway-to-node communication, relay timing, ACK transmission, duplicate protection, and cache expiry have been tested.

The next major step is validating the repeater and multi-hop communication with additional physical nodes.

**The objective is to create a modular network of remote LoRa relay nodes that can be controlled centrally through MQTT and Home Assistant, without requiring Wi-Fi connectivity at every node.**