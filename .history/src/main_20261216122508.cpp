#include <Arduino.h>
#include <RadioLib.h>
#include <ArduinoJson.h>

STM32WLx radio = new STM32WLx_Module();
static const uint32_t rfPins[] = {PA4, PA5, RADIOLIB_NC, RADIOLIB_NC, RADIOLIB_NC};
static const Module::RfSwitchMode_t rfTable[] = {
  {STM32WLx::MODE_IDLE, {LOW, LOW}},
  {STM32WLx::MODE_RX, {HIGH, LOW}},
  {STM32WLx::MODE_TX_LP, {LOW, HIGH}},
  {STM32WLx::MODE_TX_HP, {LOW, HIGH}},
  END_OF_MODE_TABLE
};
String line;

void sendLine(const String& text) {
  JsonDocument doc;
  if (deserializeJson(doc, text)) { Serial.println("Invalid JSON"); return; }
  String packet = text;
  int16_t result = radio.transmit(packet);
  Serial.print("TX result: "); Serial.println(result);
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println("LoRaE5 JSON P2P");
  radio.setRfSwitchTable(rfPins, rfTable);
  radio.tcxoVoltage = RadioLibTCXOVoltage_t::Voltage1V7;
  radio.useRegulatorLDO = false;
  ConfigLoRa_t config;
  config.frequency = RADIOLIB_UNIT_KILO(868400);
  config.bandwidth = RADIOLIB_UNIT_KILO(125);
  config.spreadingFactor = 7;
  config.codingRate = 5;
  config.syncWord = 0x12;
  config.power = 14;
  config.preambleLength = 8;
  int16_t result = radio.begin(config);
  Serial.print("Radio begin: "); Serial.println(result);
  if (result != RADIOLIB_ERR_NONE) while (true) delay(1000);
  Serial.println("Ready: enter one JSON object per line");
}

void loop() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n') { line.trim(); if (line.length()) sendLine(line); line = ""; }
    else if (c != '\r' && line.length() < 240) line += c;
  }
  String packet;
  int16_t result = radio.receive(packet, 50);
  if (result == RADIOLIB_ERR_NONE) {
    Serial.print("RX: "); Serial.println(packet);
    JsonDocument doc;
    Serial.println(deserializeJson(doc, packet) ? "Invalid received JSON" : "Valid JSON");
    Serial.print("RSSI: "); Serial.println(radio.getRSSI());
    Serial.print("SNR: "); Serial.println(radio.getSNR());
  } else if (result != RADIOLIB_ERR_RX_TIMEOUT) {
    Serial.print("RX error: "); Serial.println(result);
  }
}
