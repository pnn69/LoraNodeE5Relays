
#include <Arduino.h>
#include <RadioLib.h>
#include <ArduinoJson.h>
#include <math.h>
#include <HardwareTimer.h>

// ==================================================
// CONFIGURATION
// ==================================================

#define NODE_NAME "floor5"
#define LORA_POWER 14

#define RELAY_PIN D9
#define RELAY_ON_LEVEL HIGH
#define RELAY_OFF_LEVEL LOW

#define MAX_PULSE_SECONDS 60.0f
#define MAX_LORA_PACKET 240

// Mesh configuration
#define ENABLE_REPEATER true
#define MESSAGE_CACHE_SIZE 32
#define MESSAGE_CACHE_TIMEOUT 60000UL
#define CACHE_CLEANUP_INTERVAL 5000UL
#define REPEATER_WAIT_MS 2000UL
#define MAX_HOPS 5

// ==================================================
// RADIO
// ==================================================

STM32WLx radio = new STM32WLx_Module();

static const uint32_t rfswitch_pins[] = {
    PA4,
    PA5,
    RADIOLIB_NC,
    RADIOLIB_NC,
    RADIOLIB_NC
};

static const Module::RfSwitchMode_t rfswitch_table[] = {
    {STM32WLx::MODE_IDLE,  {LOW, LOW}},
    {STM32WLx::MODE_RX,    {HIGH, LOW}},
    {STM32WLx::MODE_TX_LP, {LOW, HIGH}},
    {STM32WLx::MODE_TX_HP, {LOW, HIGH}},
    END_OF_MODE_TABLE,
};

volatile bool radioPacketReceived = false;
bool radioListening = false;

String serialBuffer;

// ==================================================
// RELAY HARDWARE TIMER
// ==================================================

HardwareTimer *relayTimer = nullptr;

volatile bool relayActive = false;
volatile bool relayTimerExpired = false;

void relayTimerISR()
{
    digitalWrite(RELAY_PIN, RELAY_OFF_LEVEL);

    relayActive = false;
    relayTimerExpired = true;

    relayTimer->pause();
}

bool relayPulse(float durationSeconds)
{
    if (durationSeconds < 0.1f ||
        durationSeconds > MAX_PULSE_SECONDS) {
        Serial.println("[RELAY] Invalid duration");
        return false;
    }

    uint32_t durationUs =
        (uint32_t)(durationSeconds * 1000000.0f + 0.5f);

    relayTimer->pause();
    relayTimer->detachInterrupt();

    relayTimer->setOverflow(durationUs, MICROSEC_FORMAT);
    relayTimer->setCount(0);
    relayTimer->refresh();

    __HAL_TIM_CLEAR_FLAG(
        relayTimer->getHandle(),
        TIM_FLAG_UPDATE
    );

    relayTimerExpired = false;
    relayActive = true;

    relayTimer->attachInterrupt(relayTimerISR);

    digitalWrite(RELAY_PIN, RELAY_ON_LEVEL);
    relayTimer->resume();

    Serial.print("[RELAY] ON - ");
    Serial.print(durationSeconds, 2);
    Serial.println(" seconds");

    return true;
}

// ==================================================
// RADIO INTERRUPT
// ==================================================

void onRadioPacketReceived()
{
    radioPacketReceived = true;
}

// ==================================================
// MESSAGE CACHE
// ==================================================

struct CacheEntry {
    bool used = false;

    uint32_t id = 0;
    String origin;
    String type;

    uint32_t lastSeen = 0;

    bool executed = false;
    bool ackSeen = false;
    bool pendingForward = false;
    bool forwarded = false;

    uint32_t forwardDue = 0;

    String pendingPayload;
    String savedAck;
};

CacheEntry messageCache[MESSAGE_CACHE_SIZE];

uint32_t lastCacheCleanup = 0;

CacheEntry* findCache(
    uint32_t id,
    const String& origin,
    const String& type
) {
    for (int i = 0; i < MESSAGE_CACHE_SIZE; i++) {
        if (messageCache[i].used &&
            messageCache[i].id == id &&
            messageCache[i].origin == origin &&
            messageCache[i].type == type) {
            return &messageCache[i];
        }
    }

    return nullptr;
}

CacheEntry* getCache(
    uint32_t id,
    const String& origin,
    const String& type
) {
    CacheEntry* existing = findCache(id, origin, type);

    if (existing != nullptr) {
        existing->lastSeen = millis();
        return existing;
    }

    int selected = -1;

    // First find an unused entry.
    for (int i = 0; i < MESSAGE_CACHE_SIZE; i++) {
        if (!messageCache[i].used) {
            selected = i;
            break;
        }
    }

    // Otherwise find an expired entry.
    uint32_t now = millis();

    if (selected == -1) {
        for (int i = 0; i < MESSAGE_CACHE_SIZE; i++) {
            if ((uint32_t)(now - messageCache[i].lastSeen)
                >= MESSAGE_CACHE_TIMEOUT) {
                selected = i;
                break;
            }
        }
    }

    // If full, replace the oldest entry.
    if (selected == -1) {
        uint32_t oldestAge = 0;

        for (int i = 0; i < MESSAGE_CACHE_SIZE; i++) {
            uint32_t age = now - messageCache[i].lastSeen;

            if (age >= oldestAge) {
                oldestAge = age;
                selected = i;
            }
        }
    }

    messageCache[selected] = CacheEntry();

    messageCache[selected].used = true;
    messageCache[selected].id = id;
    messageCache[selected].origin = origin;
    messageCache[selected].type = type;
    messageCache[selected].lastSeen = now;

    return &messageCache[selected];
}

void cleanupCache()
{
    uint32_t now = millis();

    if ((uint32_t)(now - lastCacheCleanup)
        < CACHE_CLEANUP_INTERVAL) {
        return;
    }

    lastCacheCleanup = now;

    for (int i = 0; i < MESSAGE_CACHE_SIZE; i++) {
        if (messageCache[i].used &&
            (uint32_t)(now - messageCache[i].lastSeen)
                >= MESSAGE_CACHE_TIMEOUT) {

            messageCache[i] = CacheEntry();
        }
    }
}

// ==================================================
// RADIO TRANSMISSION
// ==================================================

bool startListening()
{
    int state = radio.startReceive();

    if (state == RADIOLIB_ERR_NONE) {
        radioListening = true;
        return true;
    }

    radioListening = false;

    Serial.print("[LORA] Receive restart failed: ");
    Serial.println(state);

    return false;
}

bool sendLoRa(String payload)
{
    if (payload.length() > MAX_LORA_PACKET) {
        Serial.println("[LORA] Packet too large");
        startListening();
        return false;
    }

    radioListening = false;

    Serial.println();
    Serial.println("[LORA TX]");
    Serial.println(payload);

    int state = radio.transmit(payload);

    if (state == RADIOLIB_ERR_NONE) {
        Serial.println("[LORA TX] Successful");
    } else {
        Serial.print("[LORA TX] Failed: ");
        Serial.println(state);
    }

    startListening();

    return state == RADIOLIB_ERR_NONE;
}

// ==================================================
// ACK GENERATION
// ==================================================

String createAck(
    uint32_t id,
    const String& origin,
    JsonArrayConst originalPath
) {
    JsonDocument ack;

    ack["type"] = "ack";
    ack["id"] = id;
    ack["from"] = NODE_NAME;
    ack["to"] = origin;
    ack["origin"] = origin;
    ack["status"] = "accepted";

    JsonArray path = ack["path"].to<JsonArray>();

    for (JsonVariantConst item : originalPath) {
        path.add(item.as<const char*>());
    }

    // Include this destination in the return route.
    path.add(NODE_NAME);

    // The ACK travels backwards through the path.
    ack["ackPos"] = (int)path.size() - 2;

    String result;
    serializeJson(ack, result);

    return result;
}

// ==================================================
// PATH HELPERS
// ==================================================

bool pathContains(JsonArrayConst path, const char* name)
{
    for (JsonVariantConst item : path) {
        if (item.as<String>() == name) {
            return true;
        }
    }

    return false;
}

// ==================================================
// FORWARD COMMAND
// ==================================================

void scheduleForward(
    CacheEntry* entry,
    const String& payload
) {
    if (!ENABLE_REPEATER || entry == nullptr) {
        return;
    }

    if (entry->ackSeen || entry->pendingForward) {
        return;
    }

    entry->pendingPayload = payload;
    entry->pendingForward = true;
    entry->forwardDue = millis() + REPEATER_WAIT_MS;

    Serial.println("[MESH] Command waiting for ACK");
    Serial.println("[MESH] Forwarding deadline: 2 seconds");
}

void processPendingForwards()
{
    uint32_t now = millis();

    for (int i = 0; i < MESSAGE_CACHE_SIZE; i++) {
        CacheEntry* entry = &messageCache[i];

        if (!entry->used ||
            !entry->pendingForward ||
            entry->ackSeen) {
            continue;
        }

        if ((int32_t)(now - entry->forwardDue) < 0) {
            continue;
        }

        entry->pendingForward = false;

        JsonDocument doc;

        DeserializationError error =
            deserializeJson(doc, entry->pendingPayload);

        if (error) {
            Serial.println("[MESH] Invalid pending message");
            continue;
        }

        int hops = doc["hops"] | 0;

        if (hops >= MAX_HOPS) {
            Serial.println("[MESH] Maximum hops reached");
            continue;
        }

        JsonArray path = doc["path"].as<JsonArray>();

        if (pathContains(path, NODE_NAME)) {
            Serial.println("[MESH] Loop prevented");
            continue;
        }

        path.add(NODE_NAME);
        doc["hops"] = hops + 1;

        String outgoing;
        serializeJson(doc, outgoing);

        Serial.print("[MESH] Forwarding command, hop ");
        Serial.println(hops + 1);

        if (sendLoRa(outgoing)) {
            entry->forwarded = true;
        }
    }
}

// ==================================================
// PROCESS ACK
// ==================================================

void processAck(JsonDocument& doc)
{
    uint32_t id = doc["id"] | 0;
    String origin = doc["origin"] | "bridge";

    Serial.print("[ACK] Received ID: ");
    Serial.println(id);

    // Stop any pending forwarding of the matching command.
    CacheEntry* commandEntry =
        findCache(id, origin, "cmd");

    if (commandEntry != nullptr) {
        commandEntry->ackSeen = true;
        commandEntry->pendingForward = false;
    }

    // Prevent duplicate ACK forwarding.
    CacheEntry* ackEntry =
        getCache(id, origin, "ack");

    if (ackEntry->forwarded) {
        Serial.println("[ACK] Duplicate ACK ignored");
        return;
    }

    int ackPos = doc["ackPos"] | -1;

    JsonArray path = doc["path"].as<JsonArray>();

    if (ackPos < 0 || ackPos >= (int)path.size()) {
        Serial.println("[ACK] Invalid return route");
        return;
    }

    String nextNode = path[ackPos].as<String>();

    // Only the designated previous hop forwards this ACK.
    if (nextNode != NODE_NAME) {
        Serial.println("[ACK] Not the next node on return route");
        return;
    }

    ackPos--;

    doc["ackPos"] = ackPos;

    String outgoing;
    serializeJson(doc, outgoing);

    Serial.println("[ACK] Forwarding acknowledgement");

    if (sendLoRa(outgoing)) {
        ackEntry->forwarded = true;
    }
}

// ==================================================
// PROCESS COMMAND
// ==================================================

void processCommand(JsonDocument& doc)
{
    uint32_t id = doc["id"] | 0;

    String origin = doc["origin"] | "bridge";
    String destination = doc["to"] | "";
    String command = doc["cmd"] | "";

    if (id == 0 || destination.length() == 0) {
        Serial.println("[MESH] Missing ID or destination");
        return;
    }

    // Add initial route information for old bridge messages.
    if (!doc["path"].is<JsonArray>()) {
        JsonArray newPath = doc["path"].to<JsonArray>();
        newPath.add(origin);
    }

    JsonArray path = doc["path"].as<JsonArray>();

    // A packet that already passed this node must not circulate.
    if (pathContains(path, NODE_NAME)) {
        Serial.println("[MESH] Message loop ignored");
        return;
    }

    CacheEntry* entry = getCache(id, origin, "cmd");

    // Destination is this node.
    if (destination == NODE_NAME) {

        Serial.println("[COMMAND] Address matches floor5");

        // Duplicate command: do not execute twice.
        if (entry->executed) {
            Serial.println("[COMMAND] Duplicate command - not executed");

            if (entry->savedAck.length() > 0) {
                Serial.println("[ACK] Resending previous ACK");
                sendLoRa(entry->savedAck);
            }

            return;
        }

        if (command != "pulse") {
            Serial.println("[COMMAND] Unknown command");
            return;
        }

        int relay = doc["relay"] | 0;

        if (relay != 1) {
            Serial.println("[COMMAND] Unknown relay");
            return;
        }

        if (!doc["duration"].is<float>() &&
            !doc["duration"].is<double>() &&
            !doc["duration"].is<int>()) {
            Serial.println("[COMMAND] Invalid duration");
            return;
        }

        float duration = doc["duration"].as<float>();

        Serial.print("[COMMAND] Requested duration: ");
        Serial.println(duration, 2);

        // Start relay first.
        if (!relayPulse(duration)) {
            return;
        }

        entry->executed = true;

        // ACK immediately after relay ON.
        String ack = createAck(id, origin, path);

        entry->savedAck = ack;

        Serial.println("[ACK] Relay accepted; sending ACK");

        sendLoRa(ack);

        return;
    }

    // Message is for another node.
    Serial.print("[MESH] Message for ");
    Serial.println(destination);

    if (!ENABLE_REPEATER) {
        Serial.println("[MESH] Repeater disabled");
        return;
    }

    int hops = doc["hops"] | 0;

    if (hops >= MAX_HOPS) {
        Serial.println("[MESH] Maximum hops reached");
        return;
    }

    // Preserve the message and wait for a direct ACK.
    String original;
    serializeJson(doc, original);

    // If this is a duplicate, it is never executed here.
    // If no ACK has arrived, a retry can be forwarded.
    if (!entry->ackSeen && !entry->pendingForward) {
        scheduleForward(entry, original);
    }
}

// ==================================================
// PROCESS INCOMING LORA MESSAGE
// ==================================================

void processPacket(const String& received)
{
    JsonDocument doc;

    DeserializationError error =
        deserializeJson(doc, received);

    if (error) {
        Serial.print("[JSON] Invalid packet: ");
        Serial.println(error.c_str());
        return;
    }

    String type = doc["type"] | "";

    if (type == "ack") {
        processAck(doc);
    } else {
        processCommand(doc);
    }
}

// ==================================================
// RECEIVE HANDLER
// ==================================================

void handleReceivedPacket()
{
    if (!radioPacketReceived) {
        return;
    }

    noInterrupts();
    radioPacketReceived = false;
    interrupts();

    radioListening = false;

    String received;

    int state = radio.readData(received);

    if (state == RADIOLIB_ERR_NONE) {

        Serial.println();
        Serial.println("========== LORA RX ==========");

        Serial.print("[RX] Payload: ");
        Serial.println(received);

        Serial.print("[RX] RSSI: ");
        Serial.print(radio.getRSSI());
        Serial.println(" dBm");

        Serial.print("[RX] SNR: ");
        Serial.print(radio.getSNR());
        Serial.println(" dB");

        processPacket(received);

        Serial.println("=============================");
    }
    else if (state == RADIOLIB_ERR_CRC_MISMATCH) {
        Serial.println("[RX] CRC error");
    }
    else {
        Serial.print("[RX] Read error: ");
        Serial.println(state);
    }

    // A transmission may already have restarted reception.
    if (!radioListening) {
        startListening();
    }
}

// ==================================================
// SERIAL TRANSMISSION
// ==================================================

void sendJSON(String json)
{
    JsonDocument doc;

    if (deserializeJson(doc, json)) {
        Serial.println("[TX] Invalid JSON");
        return;
    }

    sendLoRa(json);
}

// ==================================================
// SETUP
// ==================================================

void setup()
{
    Serial.begin(115200);
    delay(2000);

    Serial.println();
    Serial.println("==================================");
    Serial.println("       LoRa-E5 Mini");
    Serial.println("       LoRaBridge Mesh Node");
    Serial.print("       Node: ");
    Serial.println(NODE_NAME);
    Serial.println("==================================");

    // Relay initialization
    pinMode(RELAY_PIN, OUTPUT);
    digitalWrite(RELAY_PIN, RELAY_OFF_LEVEL);

    Serial.println("[RELAY] Initialized OFF");

    // Hardware relay timer
    relayTimer = new HardwareTimer(TIM2);
    relayTimer->pause();
    relayTimer->setInterruptPriority(0, 0);

    // RF switch
    radio.setRfSwitchTable(
        rfswitch_pins,
        rfswitch_table
    );

    // LoRa configuration
    Serial.println("[LORA] Initializing radio...");

    ConfigLoRa_t config = {};

    config.frequency = RADIOLIB_UNIT_KILO(868400);
    config.bandwidth = RADIOLIB_UNIT_KILO(125);
    config.spreadingFactor = 7;
    config.codingRate = 5;
    config.syncWord = 0x12;
    config.power = LORA_POWER;
    config.preambleLength = 8;

    radio.tcxoVoltage =
        RadioLibTCXOVoltage_t::Voltage1V7;

    radio.useRegulatorLDO = false;

    int state = radio.begin(config);

    Serial.print("[LORA] Radio begin returned: ");
    Serial.println(state);

    if (state != RADIOLIB_ERR_NONE) {
        Serial.println("[ERROR] LoRa initialization failed!");

        while (true) {
            delay(1000);
        }
    }

    // Radio interrupt
    radio.setIrqAction(onRadioPacketReceived);

    startListening();

    Serial.println("[LORA] Radio initialized");
    Serial.println("[LORA] Frequency: 868.4 MHz");
    Serial.println("[LORA] Bandwidth: 125 kHz");
    Serial.println("[LORA] Spreading factor: 7");
    Serial.println("[LORA] Coding rate: 5");
    Serial.println("[LORA] Sync word: 0x12");

    Serial.println();
    Serial.println("[MESH] Repeater enabled");
    Serial.println("[MESH] Cache entries: 32");
    Serial.println("[MESH] Cache expiry: 60 seconds");
    Serial.println("[MESH] Cleanup interval: 5 seconds");
    Serial.println("[MESH] Repeater wait: 2 seconds");
    Serial.println("[MESH] Maximum hops: 5");

    Serial.println();
    Serial.println("[SYSTEM] Node ready: floor5");
}

// ==================================================
// MAIN LOOP
// ==================================================

void loop()
{
    // Serial JSON input
    while (Serial.available()) {
        char c = Serial.read();

        if (c == '\n') {
            serialBuffer.trim();

            if (serialBuffer.length() > 0) {
                sendJSON(serialBuffer);
            }

            serialBuffer = "";
        }
        else if (c != '\r') {
            if (serialBuffer.length() < MAX_LORA_PACKET) {
                serialBuffer += c;
            }
        }
    }

    // Handle received LoRa packets
    handleReceivedPacket();

    // Repeater forwarding deadlines
    processPendingForwards();

    // Cache expiry
    cleanupCache();

    // Relay timer diagnostic
    if (relayTimerExpired) {
        noInterrupts();
        relayTimerExpired = false;
        interrupts();

        Serial.println("[RELAY] Hardware timer expired");
    }
}
