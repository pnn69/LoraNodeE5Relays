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
#define MESSAGE_CACHE_TIMEOUT 15000UL
#define CACHE_CLEANUP_INTERVAL 5000UL

// Improved randomized repeater delay
#define REPEATER_WAIT_MIN_MS 150UL
#define REPEATER_WAIT_MAX_MS 350UL
#define REPEATER_RETRY_INTERVAL_MS 3000UL

#define MAX_HOPS 5
#define LORA_RX_TIMEOUT_MS 1000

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
    {STM32WLx::MODE_IDLE, {LOW, LOW}},
    {STM32WLx::MODE_RX, {HIGH, LOW}},
    {STM32WLx::MODE_TX_LP, {LOW, HIGH}},
    {STM32WLx::MODE_TX_HP, {LOW, HIGH}},
    END_OF_MODE_TABLE,
};

String serialBuffer;

// ==================================================
// HEARTBEAT
// ==================================================

#define HEARTBEAT_INTERVAL_MS 43200000UL // 12 hours

uint32_t lastHeartbeat = 0;
bool heartbeatStarted = false;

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
    if (!isfinite(durationSeconds) ||
        durationSeconds < 0.1f ||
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
    uint32_t lastForwardAt = 0;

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

    for (int i = 0; i < MESSAGE_CACHE_SIZE; i++) {
        if (!messageCache[i].used) {
            selected = i;
            break;
        }
    }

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

bool sendLoRa(String payload)
{
    if (payload.length() > MAX_LORA_PACKET) {
        Serial.println("[LORA] TX packet too large");
        return false;
    }

    Serial.println("[LORA] Transmitting...");

    int state = radio.transmit(payload);

    Serial.print("[LORA] TX result: ");
    Serial.println(state);

    if (state == RADIOLIB_ERR_NONE) {
        Serial.println("[LORA] Transmission successful");
    }
    else {
        Serial.println("[LORA] Transmission failed");
    }

    return (state == RADIOLIB_ERR_NONE);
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

    path.add(NODE_NAME);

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
// IMPROVED FORWARD SCHEDULING
// ==================================================
void scheduleForward(
    CacheEntry* entry,
    const String& payload
) {
    if (!ENABLE_REPEATER || entry == nullptr) {
        return;
    }

    // Already acknowledged or scheduled
    if (entry->ackSeen || entry->pendingForward) {
        return;
    }

    uint32_t now = millis();

    // Allow forwarding again, but not too frequently
    if (entry->forwarded) {

        uint32_t elapsed = now - entry->lastForwardAt;

        if (elapsed < REPEATER_RETRY_INTERVAL_MS) {

            Serial.println(
                "[MESH] Duplicate received too soon"
            );

            return;
        }

        Serial.println(
            "[MESH] Bridge retry detected - forwarding again"
        );
    }

    uint32_t delayMs = random(
        REPEATER_WAIT_MIN_MS,
        REPEATER_WAIT_MAX_MS + 1
    );

    entry->pendingPayload = payload;
    entry->pendingForward = true;
    entry->forwardDue = now + delayMs;

    Serial.print("[MESH] Forward scheduled in ");
    Serial.print(delayMs);
    Serial.println(" ms");
}

// ==================================================
// PROCESS PENDING FORWARDS
// ==================================================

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

        if (path.isNull()) {
            Serial.println("[MESH] Missing path");
            continue;
        }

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
            entry->lastForwardAt = millis();
            entry->pendingPayload = "";
            Serial.println("[MESH] Command forwarded");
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

    CacheEntry* commandEntry =
        findCache(id, origin, "cmd");

    if (commandEntry != nullptr) {
        commandEntry->ackSeen = true;
        commandEntry->pendingForward = false;
        commandEntry->pendingPayload = "";

        Serial.println("[MESH] Pending forward cancelled by ACK");
    }

    CacheEntry* ackEntry =
        getCache(id, origin, "ack");

    if (ackEntry->forwarded) {
        Serial.println("[ACK] Duplicate ACK ignored");
        return;
    }

    int ackPos = doc["ackPos"] | -1;

    JsonArray path = doc["path"].as<JsonArray>();

    if (path.isNull() ||
        ackPos < 0 ||
        ackPos >= (int)path.size()) {

        Serial.println("[ACK] Invalid return route");
        return;
    }

    String nextNode = path[ackPos].as<String>();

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

    if (!doc["path"].is<JsonArray>()) {
        JsonArray newPath = doc["path"].to<JsonArray>();
        newPath.add(origin);
    }

    JsonArray path = doc["path"].as<JsonArray>();

    if (pathContains(path, NODE_NAME)) {
        Serial.println("[MESH] Message loop ignored");
        return;
    }

    CacheEntry* entry = getCache(id, origin, "cmd");

    // --------------------------------------------------
    // DESTINATION IS THIS NODE
    // --------------------------------------------------

    if (destination == NODE_NAME) {

        Serial.print("[COMMAND] Address matches ");
        Serial.println(NODE_NAME);

        if (entry->executed) {
            Serial.println(
                "[COMMAND] Duplicate command - not executed"
            );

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

        if (!relayPulse(duration)) {
            return;
        }

        entry->executed = true;

        String ack = createAck(id, origin, path);

        entry->savedAck = ack;

        Serial.println("[ACK] Relay accepted; sending ACK");

        sendLoRa(ack);

        return;
    }

    // --------------------------------------------------
    // DESTINATION IS ANOTHER NODE
    // --------------------------------------------------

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

    String original;
    serializeJson(doc, original);

    // Improved duplicate prevention.
    if (!entry->ackSeen && !entry->pendingForward) {

        scheduleForward(entry, original);

    } else {

        Serial.println(
            "[MESH] Command already acknowledged or pending"
        );
    }

}

// ==================================================
// PROCESS INCOMING LORA MESSAGE
// ==================================================

void processPacket(const String& packet)
{
    JsonDocument doc;

    DeserializationError error = deserializeJson(doc, packet);

    if (error) {
        Serial.println("[RX] Invalid JSON");
        return;
    }

    const char* type = doc["type"];

    if (type != nullptr && String(type) == "ack") {
        processAck(doc);
        return;
    }

    if (type != nullptr && String(type) == "heartbeat") {
        const char* node = doc["node"];

        Serial.print("[HEARTBEAT] Received from: ");
        Serial.println(node ? node : "unknown");

        return;
    }

    if (doc["cmd"].is<const char*>()) {
        processCommand(doc);
        return;
    }

    Serial.println("[RX] Unknown message type");
}

// ==================================================
// RECEIVE HANDLER
// ==================================================

void handleReceivedPacket()
{
    String received;

    int state = radio.receive(
        received,
        0,
        LORA_RX_TIMEOUT_MS
    );

    if (state == RADIOLIB_ERR_RX_TIMEOUT) {
        return;
    }

    if (state == RADIOLIB_ERR_NONE) {

        if (received.length() > MAX_LORA_PACKET) {
            Serial.println("[RX] Packet too large - discarded");
            return;
        }

        Serial.println();
        Serial.println("========== LORA RX ==========");

        Serial.print("[RX] Payload: ");
        Serial.println(received);

        Serial.print("[RX] Length: ");
        Serial.println(received.length());

        Serial.print("[RX] RSSI: ");
        Serial.println(radio.getRSSI());

        Serial.print("[RX] SNR: ");
        Serial.println(radio.getSNR());

        processPacket(received);

        Serial.println("=============================");
    }
    else {
        Serial.print("[RX] Receive error: ");
        Serial.println(state);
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
// HEARTBEAT TRANSMISSION
// ==================================================

void sendHeartbeat()
{
    JsonDocument doc;

    doc["type"] = "heartbeat";
    doc["node"] = NODE_NAME;
    doc["status"] = "online";

    String payload;
    serializeJson(doc, payload);

    Serial.println();
    Serial.println("[HEARTBEAT] Sending online status");

    if (sendLoRa(payload)) {

        Serial.println("[HEARTBEAT] Transmission successful");

        lastHeartbeat = millis();
        heartbeatStarted = true;

    }
    else {
        Serial.println("[HEARTBEAT] Transmission failed");
    }
}

void processHeartbeat()
{
    if (!heartbeatStarted) {
        sendHeartbeat();
        return;
    }

    if ((uint32_t)(millis() - lastHeartbeat)
        >= HEARTBEAT_INTERVAL_MS) {

        sendHeartbeat();
    }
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
    Serial.println(" LoRa-E5 Mini");
    Serial.println(" LoRaBridge Mesh Node");
    Serial.print(" Node: ");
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

    // Randomize repeater scheduling
    randomSeed(micros());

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

    Serial.println("[LORA] Radio initialized");
    Serial.println("[LORA] Frequency: 868.4 MHz");
    Serial.println("[LORA] Bandwidth: 125 kHz");
    Serial.println("[LORA] Spreading factor: 7");
    Serial.println("[LORA] Coding rate: 5");
    Serial.println("[LORA] Sync word: 0x12");

    Serial.println();
    Serial.println("[MESH] Repeater enabled");
    Serial.println("[MESH] Cache entries: 32");
    Serial.println("[MESH] Cache expiry: 15 seconds");
    Serial.println("[MESH] Cleanup interval: 5 seconds");
    Serial.println("[MESH] Repeater wait: 150-350 ms");
    Serial.println("[MESH] Maximum hops: 5");

    Serial.println();
    Serial.print("[SYSTEM] Node ready: ");
    Serial.println(NODE_NAME);

    // Initial heartbeat
    sendHeartbeat();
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

    // Receive LoRa messages
    handleReceivedPacket();

    // Process scheduled mesh forwarding
    processPendingForwards();

    // Remove expired cache entries
    cleanupCache();

    // Relay timer diagnostic
    if (relayTimerExpired) {
        noInterrupts();
        relayTimerExpired = false;
        interrupts();

        Serial.println("[RELAY] Hardware timer expired");
    }

    // Heartbeat every 12 hours
    processHeartbeat();
}