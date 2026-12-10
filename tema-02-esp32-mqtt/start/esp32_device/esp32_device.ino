
#include <Arduino.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "config.h"
#include "connection.h"

// ----------------------------------------------------
// CONFIGURARE COZI
// ----------------------------------------------------

#define ALARM_QUEUE_LENGTH   10
#define COMMAND_QUEUE_LENGTH 10

// COMMAND_MAX_LEN trebuie definit și în connection.h,
// deoarece este folosit și de connection.cpp.

struct AlarmEvent {
    float temperature;
    float threshold;
};

struct CommandMessage {
    char text[COMMAND_MAX_LEN];
};

// ----------------------------------------------------
// VARIABILE GLOBALE
// ----------------------------------------------------

QueueHandle_t alarmQueue = nullptr;
QueueHandle_t commandQueue = nullptr;

volatile uint32_t periodMs = PERIOD_MS_INITIAL;
volatile float threshold = THRESHOLD_INITIAL;
volatile uint32_t minIntervalMs = MIN_INTERARRIVAL_MS;

// ----------------------------------------------------
// CITIRE TEMPERATURĂ
// ----------------------------------------------------

float read_temperature(void) {
    return temperatureRead();
}

// ----------------------------------------------------
// TASK 1 - PERIODIC
// Citește temperatura și publică telemetria.
// Dacă temperatura depășește pragul, trimite un eveniment
// în coada de alarme.
// ----------------------------------------------------

void periodic_task(void *parameter) {

    TickType_t lastWakeTime = xTaskGetTickCount();

    while (true) {

        uint32_t currentPeriod = periodMs;
        float currentThreshold = threshold;

        // Citire temperatură
        float temperature = read_temperature();

        // Timestamp UTC
        long long timestamp = (long long)epoch_ms();

        // Construire mesaj telemetrie
        char message[128];

        snprintf(
            message,
            sizeof(message),
            "%s;%lld;%.2f",
            DEVICE_ID,
            timestamp,
            temperature
        );

        // Publicare MQTT
        mqtt_publish("telemetry", message);

        Serial.printf(
            "[PERIODIC] Temperatura: %.2f C | Prag: %.2f C\n",
            temperature,
            currentThreshold
        );

        // Verificare prag temperatură
        if (temperature > currentThreshold) {

            AlarmEvent event;

            event.temperature = temperature;
            event.threshold = currentThreshold;

            // Trimitere non-blocking în coada de alarme
            if (xQueueSend(alarmQueue, &event, 0) != pdTRUE) {

                Serial.println(
                    "[PERIODIC] Eroare: coada de alarme este plina!"
                );
            }
        }

        // Programare periodică absolută
        TickType_t interval = pdMS_TO_TICKS(currentPeriod);

        if (interval == 0) {
            interval = 1;
        }

        xTaskDelayUntil(&lastWakeTime, interval);
    }
}

// ----------------------------------------------------
// TASK 2 - SPORADIC
// Primește evenimente din coada de alarme.
// Publică alarma doar dacă a trecut intervalul minim
// dintre două alarme publicate.
// ----------------------------------------------------

void sporadic_task(void *parameter) {

    AlarmEvent event;

    uint32_t lastAlarmTime = 0;
    bool hasPublishedAlarm = false;

    while (true) {

        // Așteaptă un eveniment
        if (xQueueReceive(alarmQueue, &event, portMAX_DELAY) == pdTRUE) {

            uint32_t currentTime = millis();
            uint32_t currentMinInterval = minIntervalMs;

            // Verificare interval minim
            if (
                hasPublishedAlarm &&
                (uint32_t)(currentTime - lastAlarmTime)
                    < currentMinInterval
            ) {

                Serial.println(
                    "[SPORADIC] Alarma ignorata: interval minim nerespectat."
                );

                continue;
            }

            // Construire mesaj alarmă
            char message[160];

            long long timestamp = (long long)epoch_ms();

            snprintf(
                message,
                sizeof(message),
                "%s;%lld;%.2f;%.2f",
                DEVICE_ID,
                timestamp,
                event.temperature,
                event.threshold
            );

            // Publicare alarmă
            if (mqtt_publish("alarm", message)) {

                lastAlarmTime = currentTime;
                hasPublishedAlarm = true;

                Serial.printf(
                    "[SPORADIC] Alarma publicata! Temperatura: %.2f C\n",
                    event.temperature
                );
            }
            else {

                Serial.println(
                    "[SPORADIC] Eroare la publicarea alarmei."
                );
            }
        }
    }
}

// ----------------------------------------------------
// TASK 3 - APERIODIC
// Primește și procesează comenzile MQTT.
// ----------------------------------------------------

void aperiodic_task(void *parameter) {

    CommandMessage command;

    while (true) {

        // Așteaptă o comandă
        if (xQueueReceive(commandQueue, &command, portMAX_DELAY) == pdTRUE) {

            char input[COMMAND_MAX_LEN];

            strncpy(
                input,
                command.text,
                sizeof(input) - 1
            );

            input[sizeof(input) - 1] = '\0';

            char response[160] = "OK";

            char *saveptr = nullptr;

            char *cmd = strtok_r(
                input,
                " \t\r\n",
                &saveptr
            );

            char *arg = strtok_r(
                nullptr,
                " \t\r\n",
                &saveptr
            );

            char *extra = strtok_r(
                nullptr,
                " \t\r\n",
                &saveptr
            );

            // ------------------------------------------------
            // SET_INTERVAL <ms>
            // ------------------------------------------------

            if (cmd != nullptr && strcmp(cmd, "SET_INTERVAL") == 0) {

                if (arg == nullptr || extra != nullptr) {

                    snprintf(
                        response,
                        sizeof(response),
                        "ERROR SET_INTERVAL necesita un singur argument"
                    );
                }
                else {

                    char *endptr;
                    unsigned long value = strtoul(arg, &endptr, 10);

                    if (
                        endptr == arg ||
                        *endptr != '\0' ||
                        value == 0 ||
                        value > UINT32_MAX
                    ) {

                        snprintf(
                            response,
                            sizeof(response),
                            "ERROR Interval invalid"
                        );
                    }
                    else {

                        periodMs = (uint32_t)value;

                        snprintf(
                            response,
                            sizeof(response),
                            "OK SET_INTERVAL periodMs=%lu",
                            (unsigned long)periodMs
                        );
                    }
                }
            }

            // ------------------------------------------------
            // SET_THRESHOLD <valoare>
            // ------------------------------------------------

            else if (
                cmd != nullptr &&
                strcmp(cmd, "SET_THRESHOLD") == 0
            ) {

                if (arg == nullptr || extra != nullptr) {

                    snprintf(
                        response,
                        sizeof(response),
                        "ERROR SET_THRESHOLD necesita un singur argument"
                    );
                }
                else {

                    char *endptr;

                    float value = strtof(arg, &endptr);

                    if (
                        endptr == arg ||
                        *endptr != '\0' ||
                        !isfinite(value)
                    ) {

                        snprintf(
                            response,
                            sizeof(response),
                            "ERROR Prag invalid"
                        );
                    }
                    else {

                        threshold = value;

                        snprintf(
                            response,
                            sizeof(response),
                            "OK SET_THRESHOLD threshold=%.2f",
                            (double)threshold
                        );
                    }
                }
            }

            // ------------------------------------------------
            // SET_MIN_INTERVAL <ms>
            // ------------------------------------------------

            else if (
                cmd != nullptr &&
                strcmp(cmd, "SET_MIN_INTERVAL") == 0
            ) {

                if (arg == nullptr || extra != nullptr) {

                    snprintf(
                        response,
                        sizeof(response),
                        "ERROR SET_MIN_INTERVAL necesita un singur argument"
                    );
                }
                else {

                    char *endptr;

                    unsigned long value = strtoul(
                        arg,
                        &endptr,
                        10
                    );

                    if (
                        endptr == arg ||
                        *endptr != '\0' ||
                        value > UINT32_MAX
                    ) {

                        snprintf(
                            response,
                            sizeof(response),
                            "ERROR Interval minim invalid"
                        );
                    }
                    else {

                        minIntervalMs = (uint32_t)value;

                        snprintf(
                            response,
                            sizeof(response),
                            "OK SET_MIN_INTERVAL minIntervalMs=%lu",
                            (unsigned long)minIntervalMs
                        );
                    }
                }
            }

            // ------------------------------------------------
            // RESET
            // ------------------------------------------------

            else if (cmd != nullptr && strcmp(cmd, "RESET") == 0) {

                if (arg != nullptr) {

                    snprintf(
                        response,
                        sizeof(response),
                        "ERROR RESET nu accepta argumente"
                    );
                }
                else {

                    periodMs = PERIOD_MS_INITIAL;
                    threshold = THRESHOLD_INITIAL;
                    minIntervalMs = MIN_INTERARRIVAL_MS;

                    snprintf(
                        response,
                        sizeof(response),
                        "OK RESET periodMs=%lu threshold=%.2f minIntervalMs=%lu",
                        (unsigned long)periodMs,
                        (double)threshold,
                        (unsigned long)minIntervalMs
                    );
                }
            }

            // ------------------------------------------------
            // STATUS
            // ------------------------------------------------

            else if (cmd != nullptr && strcmp(cmd, "STATUS") == 0) {

                if (arg != nullptr) {

                    snprintf(
                        response,
                        sizeof(response),
                        "ERROR STATUS nu accepta argumente"
                    );
                }
                else {

                    snprintf(
                        response,
                        sizeof(response),
                        "OK STATUS periodMs=%lu threshold=%.2f minIntervalMs=%lu",
                        (unsigned long)periodMs,
                        (double)threshold,
                        (unsigned long)minIntervalMs
                    );
                }
            }

            // ------------------------------------------------
            // COMANDA NECUNOSCUTA
            // ------------------------------------------------

            else {

                snprintf(
                    response,
                    sizeof(response),
                    "ERROR Comanda necunoscuta"
                );
            }

            // ------------------------------------------------
            // PUBLICARE RASPUNS STATUS
            // ------------------------------------------------

            char statusMessage[256];

            long long timestamp = (long long)epoch_ms();

            snprintf(
                statusMessage,
                sizeof(statusMessage),
                "%s;%lld;%s",
                DEVICE_ID,
                timestamp,
                response
            );

            mqtt_publish("status", statusMessage);

            Serial.printf(
                "[APERIODIC] Comanda: %s | Raspuns: %s\n",
                command.text,
                response
            );
        }
    }
}

// ----------------------------------------------------
// CALLBACK MQTT
// Este apelat din connection.cpp.
// Copiază mesajul în coadă, fără să păstreze pointerul
// primit de la callback.
// ----------------------------------------------------

void command_received(const char *text) {

    if (text == nullptr || commandQueue == nullptr) {
        return;
    }

    Serial.printf(
        "[MQTT] Comanda primita: %s\n",
        text
    );

    CommandMessage command;

    strncpy(
        command.text,
        text,
        COMMAND_MAX_LEN - 1
    );

    command.text[COMMAND_MAX_LEN - 1] = '\0';

    // Trimitere non-blocking în coada de comenzi
    if (xQueueSend(commandQueue, &command, 0) != pdTRUE) {

        Serial.println(
            "[MQTT] Eroare: coada de comenzi este plina!"
        );
    }
}

// ----------------------------------------------------
// SETUP
// ----------------------------------------------------

void setup() {

    Serial.begin(115200);

    delay(1000);

    Serial.println();
    Serial.println("================================");
    Serial.println(" SSATR IoT - ESP32");
    Serial.println("================================");

    // Creare coada alarme
    alarmQueue = xQueueCreate(
        ALARM_QUEUE_LENGTH,
        sizeof(AlarmEvent)
    );

    // Creare coada comenzi
    commandQueue = xQueueCreate(
        COMMAND_QUEUE_LENGTH,
        sizeof(CommandMessage)
    );

    // Verificare cozi
    if (alarmQueue == nullptr || commandQueue == nullptr) {

        Serial.println(
            "[SETUP] Eroare la crearea cozilor FreeRTOS!"
        );

        while (true) {
            delay(1000);
        }
    }

    Serial.println("[SETUP] Cozile FreeRTOS au fost create.");

    // Conectare Wi-Fi, sincronizare timp și pornire MQTT
    wifi_connect();

    time_sync();

    mqtt_start();

    Serial.println("[SETUP] Conexiunea MQTT a fost initializata.");

    // Pornire task periodic
    BaseType_t result1 = xTaskCreate(
        periodic_task,
        "PeriodicTask",
        4096,
        nullptr,
        3,
        nullptr
    );

    // Pornire task sporadic
    BaseType_t result2 = xTaskCreate(
        sporadic_task,
        "SporadicTask",
        4096,
        nullptr,
        3,
        nullptr
    );

    // Pornire task aperiodic
    BaseType_t result3 = xTaskCreate(
        aperiodic_task,
        "AperiodicTask",
        4096,
        nullptr,
        3,
        nullptr
    );

    if (
        result1 != pdPASS ||
        result2 != pdPASS ||
        result3 != pdPASS
    ) {

        Serial.println(
            "[SETUP] Eroare la pornirea task-urilor!"
        );

        while (true) {
            delay(1000);
        }
    }

    Serial.println("[SETUP] Toate task-urile au fost pornite.");
}

// ----------------------------------------------------
// LOOP
// Logica aplicației rulează în task-urile FreeRTOS.
// ----------------------------------------------------

void loop() {

    vTaskDelay(pdMS_TO_TICKS(1000));
}
