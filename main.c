/*
 * Dawson Semonasky — Final Real-Time Systems Capstone
 * Connected Patient Safety Controller
 *
 * Portfolio goal:
 *   Demonstrate the embedded systems skills used in electrical engineering and
 *   medical-device development: deterministic scheduling, sensor acquisition,
 *   interrupt handling, IPC, synchronized shared state, fault detection,
 *   degraded operation, WCET evidence, and hardware/software integration.
 *
 * IMPORTANT:
 *   This is an educational portfolio prototype. It is not a clinically
 *   validated device and must not be used for patient care.
 *
 * Apps 1–5 integration:
 *   App 1: Wi-Fi HTTP status dashboard and system heartbeat
 *   App 2: Rate-monotonic periodic tasks with WCET measurement
 *   App 3: GPIO ISR, scope pulse, debounce, and deferred bottom-half work
 *   App 4: Priority-inheritance mutex protecting shared system state
 *   App 5: Queue, event group, and direct-to-task notification pipeline
 *
 * Wokwi hardware:
 *   GPIO 18: red SERVICE TEST button to GND, internal pull-up enabled
 *   GPIO 19: ISR scope pulse for the logic analyzer
 *
 * Demonstrated fault:
 *   Press GPIO 18 to simulate a five-second patient-sensor disconnect. The
 *   controller must detect the invalid data, enter DEGRADED mode, activate an
 *   alarm, continue running its remaining tasks, and recover after valid data
 *   returns.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

/* -------------------------------------------------------------------------- */
/* Build controls                                                              */
/* -------------------------------------------------------------------------- */

/* Final design uses the faster/lighter direct-notification path. Set to 0 to
 * repeat the App 3 binary-semaphore comparison without rewriting the ISR. */
#ifndef USE_DIRECT_NOTIFICATION
#define USE_DIRECT_NOTIFICATION 1
#endif

/* Set to 0 if Wi-Fi is unavailable and the serial monitor is preferred. */
#ifndef USE_WEB_MONITOR
#define USE_WEB_MONITOR 0
#endif

#define BUTTON_GPIO             GPIO_NUM_18
#define ISR_PULSE_GPIO          GPIO_NUM_19
#define BUTTON_DEBOUNCE_US      200000LL
#define SENSOR_PERIOD_MS        10
#define SENSOR_QUEUE_DEPTH      8
#define SENSOR_TIMEOUT_MS       50
#define FAULT_TEST_DURATION_MS  5000
#define RECOVERY_VALID_SAMPLES  5

#define WIFI_SSID               "Wokwi-GUEST"
#define WIFI_PASSWORD           ""

#define EVT_SENSOR_READY        BIT0
#define EVT_PATIENT_SAFE        BIT1
#define EVT_ALARM_ACTIVE        BIT2
#define EVT_DEGRADED_MODE       BIT3
#define EVT_SELF_TEST_ACTIVE    BIT4

#define ALL_DEVICE_BITS (EVT_SENSOR_READY | EVT_PATIENT_SAFE | \
                         EVT_ALARM_ACTIVE | EVT_DEGRADED_MODE | \
                         EVT_SELF_TEST_ACTIVE)

static const char *TAG = "patient_safety";

/* -------------------------------------------------------------------------- */
/* Data contracts                                                              */
/* -------------------------------------------------------------------------- */

typedef struct {
    uint32_t sequence;
    int64_t timestamp_us;
    uint16_t heart_rate_bpm;
    int16_t ecg_mv;
    bool lead_connected;
} patient_sample_t;

typedef struct {
    uint32_t latest_sequence;
    uint32_t processed_samples;
    uint32_t dropped_samples;
    uint32_t alarm_count;
    uint32_t test_count;

    uint16_t heart_rate_bpm;
    int16_t ecg_mv;
    bool lead_connected;
    bool alarm_active;
    bool degraded_mode;
    bool self_test_active;

    uint64_t isr_latency_last_us;
    uint64_t isr_latency_max_us;
    uint64_t sensor_wcet_max_us;
    uint64_t analysis_wcet_max_us;
    uint64_t alarm_wcet_max_us;

    uint32_t heartbeat_sensor;
    uint32_t heartbeat_analysis;
    uint32_t heartbeat_alarm;
    uint32_t heartbeat_safety_input;

    char fault_reason[64];
} device_state_t;

/* Queue contract:
 *   Producer: sensor_acquisition_task, 100 samples/s
 *   Consumer: safety_analysis_task, one consumer
 *   Depth: 8 samples = 80 ms of burst capacity at 10 ms/sample
 *   Back pressure: discard oldest sample and preserve newest sample
 *   Reason: current physiological state is more useful than stale telemetry. */
static QueueHandle_t sample_queue;

/* Event-group contract:
 *   Device-wide state flags read by alarm handling, health monitoring, and web
 *   status. Multiple independent state conditions fit an event group better
 *   than several unrelated binary semaphores. */
static EventGroupHandle_t device_events;

/* Mutex contract:
 *   Protects the multi-field state snapshot. A FreeRTOS mutex provides priority
 *   inheritance if the high-priority alarm task needs state while a lower-
 *   priority task owns it. */
static SemaphoreHandle_t state_mutex;
static device_state_t state;

/* ISR-to-task contract */
static TaskHandle_t safety_input_handle;
#if !USE_DIRECT_NOTIFICATION
static SemaphoreHandle_t safety_input_sem;
#endif

/* Fault-test state is written by the high-priority bottom half and read by the
 * periodic sensor task. Critical sections keep the two fields consistent. */
static portMUX_TYPE fault_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool fault_test_requested;
static volatile TickType_t fault_test_clear_tick;

/* ISR telemetry */
static volatile int64_t isr_entry_time_us;
static volatile int64_t last_button_edge_us;

#if USE_WEB_MONITOR
static EventGroupHandle_t wifi_events;
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAILED_BIT    BIT1
static int wifi_retry_count;
#endif

/* -------------------------------------------------------------------------- */
/* Helpers                                                                     */
/* -------------------------------------------------------------------------- */

static void update_wcet(uint64_t *maximum, int64_t start_us)
{
    uint64_t elapsed = (uint64_t)(esp_timer_get_time() - start_us);
    if (elapsed > *maximum) {
        *maximum = elapsed;
    }
}

static void copy_state(device_state_t *destination)
{
    if (xSemaphoreTake(state_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
        *destination = state;
        xSemaphoreGive(state_mutex);
    } else {
        memset(destination, 0, sizeof(*destination));
        snprintf(destination->fault_reason, sizeof(destination->fault_reason),
                 "State snapshot unavailable");
    }
}

static void set_fault_reason_locked(const char *reason)
{
    snprintf(state.fault_reason, sizeof(state.fault_reason), "%s", reason);
}

static const char *device_mode_string(const device_state_t *snapshot)
{
    if (snapshot->self_test_active) {
        return "SELF-TEST";
    }
    if (snapshot->degraded_mode) {
        return "DEGRADED";
    }
    return "NORMAL";
}

/* -------------------------------------------------------------------------- */
/* App 3 — ISR and high-priority bottom half                                   */
/* -------------------------------------------------------------------------- */

static void IRAM_ATTR service_test_isr(void *arg)
{
    (void)arg;
    int64_t now = esp_timer_get_time();

    if ((now - last_button_edge_us) < BUTTON_DEBOUNCE_US) {
        return;
    }
    last_button_edge_us = now;

    gpio_set_level(ISR_PULSE_GPIO, 1);
    isr_entry_time_us = now;

    BaseType_t higher_priority_task_woken = pdFALSE;
#if USE_DIRECT_NOTIFICATION
    vTaskNotifyGiveFromISR(safety_input_handle, &higher_priority_task_woken);
#else
    xSemaphoreGiveFromISR(safety_input_sem, &higher_priority_task_woken);
#endif

    gpio_set_level(ISR_PULSE_GPIO, 0);
    portYIELD_FROM_ISR(higher_priority_task_woken);
}

static void safety_input_task(void *arg)
{
    (void)arg;

    for (;;) {
#if USE_DIRECT_NOTIFICATION
        uint32_t received = ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (received == 0) {
            continue;
        }
#else
        if (xSemaphoreTake(safety_input_sem, portMAX_DELAY) != pdTRUE) {
            continue;
        }
#endif

        int64_t wake_time_us = esp_timer_get_time();
        uint64_t latency_us = (uint64_t)(wake_time_us - isr_entry_time_us);
        TickType_t clear_tick = xTaskGetTickCount() +
                                pdMS_TO_TICKS(FAULT_TEST_DURATION_MS);

        portENTER_CRITICAL(&fault_mux);
        fault_test_requested = true;
        fault_test_clear_tick = clear_tick;
        portEXIT_CRITICAL(&fault_mux);

        xEventGroupSetBits(device_events, EVT_SELF_TEST_ACTIVE);

        uint32_t test_number = 0;
        if (xSemaphoreTake(state_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
            state.isr_latency_last_us = latency_us;
            if (latency_us > state.isr_latency_max_us) {
                state.isr_latency_max_us = latency_us;
            }
            state.self_test_active = true;
            state.test_count++;
            test_number = state.test_count;
            state.heartbeat_safety_input++;
            set_fault_reason_locked("Injected patient-sensor disconnect");
            xSemaphoreGive(state_mutex);
        }

        ESP_LOGW(TAG,
                 "SERVICE TEST #%lu: sensor disconnect injected for %d ms; "
                 "ISR-to-task latency=%llu us",
                 (unsigned long)test_number,
                 FAULT_TEST_DURATION_MS,
                 (unsigned long long)latency_us);
    }
}

/* -------------------------------------------------------------------------- */
/* App 2 + App 5 — periodic producer and queue                                 */
/* -------------------------------------------------------------------------- */

static int16_t simulated_ecg_sample(uint32_t phase)
{
    /* Simple deterministic 1-second waveform at 100 Hz. Values are for system
     * behavior demonstration only, not physiological analysis. */
    if (phase == 8)  return 180;
    if (phase == 9)  return 850;
    if (phase == 10) return 1200;
    if (phase == 11) return 500;
    if (phase == 12) return -120;
    if (phase >= 13 && phase <= 16) return 80;
    return (int16_t)((phase % 20) - 10);
}

static bool fault_test_is_active(TickType_t now)
{
    bool active;

    portENTER_CRITICAL(&fault_mux);
    active = fault_test_requested;
    if (active && (int32_t)(now - fault_test_clear_tick) >= 0) {
        fault_test_requested = false;
        active = false;
    }
    portEXIT_CRITICAL(&fault_mux);

    return active;
}

static void sensor_acquisition_task(void *arg)
{
    (void)arg;
    TickType_t last_release = xTaskGetTickCount();
    const TickType_t period = pdMS_TO_TICKS(SENSOR_PERIOD_MS);
    uint32_t sequence = 0;
    bool prior_test_active = false;

    for (;;) {
        int64_t start_us = esp_timer_get_time();
        TickType_t now_tick = xTaskGetTickCount();
        bool test_active = fault_test_is_active(now_tick);

        if (prior_test_active && !test_active) {
            xEventGroupClearBits(device_events, EVT_SELF_TEST_ACTIVE);
            if (xSemaphoreTake(state_mutex, pdMS_TO_TICKS(5)) == pdTRUE) {
                state.self_test_active = false;
                set_fault_reason_locked("Waiting for valid sensor recovery samples");
                xSemaphoreGive(state_mutex);
            }
            ESP_LOGI(TAG, "Injected disconnect ended; validating recovery data");
        }
        prior_test_active = test_active;

        sequence++;
        patient_sample_t sample = {
            .sequence = sequence,
            .timestamp_us = esp_timer_get_time(),
            .heart_rate_bpm = (uint16_t)(72 + ((sequence / 100) % 3)),
            .ecg_mv = simulated_ecg_sample(sequence % 100),
            .lead_connected = !test_active,
        };

        if (xQueueSend(sample_queue, &sample, 0) != pdPASS) {
            patient_sample_t discarded;
            (void)xQueueReceive(sample_queue, &discarded, 0);
            (void)xQueueSend(sample_queue, &sample, 0);

            if (xSemaphoreTake(state_mutex, pdMS_TO_TICKS(5)) == pdTRUE) {
                state.dropped_samples++;
                xSemaphoreGive(state_mutex);
            }
        }

        if (xSemaphoreTake(state_mutex, pdMS_TO_TICKS(5)) == pdTRUE) {
            state.heartbeat_sensor++;
            update_wcet(&state.sensor_wcet_max_us, start_us);
            xSemaphoreGive(state_mutex);
        }

        vTaskDelayUntil(&last_release, period);
    }
}

/* -------------------------------------------------------------------------- */
/* App 5 — consumer, safety state machine, and event group                     */
/* -------------------------------------------------------------------------- */

static void safety_analysis_task(void *arg)
{
    (void)arg;
    uint32_t valid_recovery_streak = 0;
    bool previous_alarm = false;

    for (;;) {
        patient_sample_t sample;
        bool received = xQueueReceive(sample_queue, &sample,
                                      pdMS_TO_TICKS(SENSOR_TIMEOUT_MS)) == pdTRUE;
        int64_t start_us = esp_timer_get_time();

        bool alarm = false;
        bool degraded = false;
        const char *reason = "No active fault";

        if (!received) {
            alarm = true;
            degraded = true;
            valid_recovery_streak = 0;
            reason = "Sensor data timeout";
        } else if (!sample.lead_connected) {
            alarm = true;
            degraded = true;
            valid_recovery_streak = 0;
            reason = "Patient sensor disconnected";
        } else if (sample.heart_rate_bpm < 50 || sample.heart_rate_bpm > 120) {
            alarm = true;
            degraded = false;
            valid_recovery_streak = 0;
            reason = "Heart rate outside configured safety limits";
        } else {
            valid_recovery_streak++;
            if (valid_recovery_streak < RECOVERY_VALID_SAMPLES && previous_alarm) {
                alarm = true;
                degraded = true;
                reason = "Confirming stable recovery data";
            }
        }

        if (alarm) {
            xEventGroupSetBits(device_events, EVT_ALARM_ACTIVE);
            xEventGroupClearBits(device_events, EVT_PATIENT_SAFE);
        } else {
            xEventGroupClearBits(device_events, EVT_ALARM_ACTIVE);
            xEventGroupSetBits(device_events, EVT_PATIENT_SAFE | EVT_SENSOR_READY);
        }

        if (degraded) {
            xEventGroupSetBits(device_events, EVT_DEGRADED_MODE);
        } else {
            xEventGroupClearBits(device_events, EVT_DEGRADED_MODE);
        }

        if (xSemaphoreTake(state_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
            if (received) {
                state.latest_sequence = sample.sequence;
                state.heart_rate_bpm = sample.heart_rate_bpm;
                state.ecg_mv = sample.ecg_mv;
                state.lead_connected = sample.lead_connected;
                state.processed_samples++;
            } else {
                state.lead_connected = false;
            }

            if (alarm && !previous_alarm) {
                state.alarm_count++;
            }
            state.alarm_active = alarm;
            state.degraded_mode = degraded;
            set_fault_reason_locked(reason);
            state.heartbeat_analysis++;
            update_wcet(&state.analysis_wcet_max_us, start_us);
            xSemaphoreGive(state_mutex);
        }

        previous_alarm = alarm;
    }
}

/* -------------------------------------------------------------------------- */
/* App 4 — high-priority alarm response sharing a priority-inheritance mutex   */
/* -------------------------------------------------------------------------- */

static void alarm_response_task(void *arg)
{
    (void)arg;
    EventBits_t previous_bits = 0;

    for (;;) {
        int64_t start_us = esp_timer_get_time();
        EventBits_t bits = xEventGroupGetBits(device_events);
        EventBits_t alarm_bits = bits & (EVT_ALARM_ACTIVE |
                                        EVT_DEGRADED_MODE |
                                        EVT_SELF_TEST_ACTIVE);

        if (alarm_bits != previous_bits) {
            device_state_t snapshot;
            copy_state(&snapshot);

            if (bits & EVT_ALARM_ACTIVE) {
                ESP_LOGE(TAG,
                         "ALARM ACTIVE | mode=%s | HR=%u bpm | lead=%s | %s",
                         device_mode_string(&snapshot),
                         snapshot.heart_rate_bpm,
                         snapshot.lead_connected ? "connected" : "DISCONNECTED",
                         snapshot.fault_reason);
            } else {
                ESP_LOGI(TAG,
                         "ALARM CLEARED | mode=%s | HR=%u bpm | sensor recovered",
                         device_mode_string(&snapshot),
                         snapshot.heart_rate_bpm);
            }
            previous_bits = alarm_bits;
        }

        if (xSemaphoreTake(state_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
            state.heartbeat_alarm++;
            update_wcet(&state.alarm_wcet_max_us, start_us);
            xSemaphoreGive(state_mutex);
        }

        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

/* -------------------------------------------------------------------------- */
/* Verification evidence / serial monitor                                     */
/* -------------------------------------------------------------------------- */

static void verification_monitor_task(void *arg)
{
    (void)arg;

    for (;;) {
        device_state_t snapshot;
        copy_state(&snapshot);
        EventBits_t bits = xEventGroupGetBits(device_events) & ALL_DEVICE_BITS;

        /*
         * printf() is used here instead of ESP_LOGI so the verification
         * evidence remains visible even when the Wokwi/ESP-IDF build filters
         * information-level log messages.
         */
        printf(
            "VERIFY mode=%s HR=%u lead=%s alarm=%s q=%u/%u bits=0x%02lx "
            "WCET[sen=%llu ana=%llu alarm=%llu]us "
            "HB[%lu,%lu,%lu,%lu] dropped=%lu\\n",
            device_mode_string(&snapshot),
            snapshot.heart_rate_bpm,
            snapshot.lead_connected ? "OK" : "FAULT",
            snapshot.alarm_active ? "ON" : "OFF",
            (unsigned)uxQueueMessagesWaiting(sample_queue),
            SENSOR_QUEUE_DEPTH,
            (unsigned long)bits,
            (unsigned long long)snapshot.sensor_wcet_max_us,
            (unsigned long long)snapshot.analysis_wcet_max_us,
            (unsigned long long)snapshot.alarm_wcet_max_us,
            (unsigned long)snapshot.heartbeat_sensor,
            (unsigned long)snapshot.heartbeat_analysis,
            (unsigned long)snapshot.heartbeat_alarm,
            (unsigned long)snapshot.heartbeat_safety_input,
            (unsigned long)snapshot.dropped_samples);

        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}

/* -------------------------------------------------------------------------- */
/* App 1 — browser dashboard on Core 0                                         */
/* -------------------------------------------------------------------------- */

#if USE_WEB_MONITOR
static const char DASHBOARD_HTML[] =
"<!doctype html><html><head><meta charset='utf-8'>"
"<meta name='viewport' content='width=device-width,initial-scale=1'>"
"<title>Patient Safety Controller</title>"
"<style>"
"body{font-family:Arial,sans-serif;background:#eef3f7;color:#17212b;margin:0}"
"header{background:#15364b;color:white;padding:22px 7vw}"
"main{max-width:1050px;margin:auto;padding:24px}"
".notice{background:#fff4cf;border-left:5px solid #c48700;padding:12px;margin-bottom:18px}"
".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(210px,1fr));gap:14px}"
".card{background:white;border-radius:12px;padding:18px;box-shadow:0 4px 14px #0002}"
".label{font-size:.78rem;color:#5d6b76;text-transform:uppercase;letter-spacing:.08em}"
".value{font-size:1.65rem;font-weight:700;margin-top:8px}"
".ok{color:#087a4b}.bad{color:#b42318}.warn{color:#9a6700}"
"table{width:100%;border-collapse:collapse;background:white;margin-top:16px}"
"th,td{padding:10px;border-bottom:1px solid #d9e1e7;text-align:left}"
"code{font-size:.9rem}footer{padding:20px 0;color:#61717e;font-size:.85rem}"
"</style></head><body>"
"<header><h1>Connected Patient Safety Controller</h1>"
"<p>Real-time embedded medical-device portfolio prototype</p></header>"
"<main><div class='notice'><b>Educational prototype:</b> not for clinical use. "
"Press the GPIO 18 service-test button to inject a five-second sensor fault.</div>"
"<div class='grid'>"
"<div class='card'><div class='label'>Heart Rate</div><div id='hr' class='value'>--</div></div>"
"<div class='card'><div class='label'>Device Mode</div><div id='mode' class='value'>--</div></div>"
"<div class='card'><div class='label'>Alarm</div><div id='alarm' class='value'>--</div></div>"
"<div class='card'><div class='label'>Sensor Lead</div><div id='lead' class='value'>--</div></div>"
"<div class='card'><div class='label'>Queue Depth</div><div id='queue' class='value'>--</div></div>"
"<div class='card'><div class='label'>ISR Max Latency</div><div id='lat' class='value'>--</div></div>"
"</div>"
"<table><tr><th>Evidence</th><th>Value</th></tr>"
"<tr><td>Sensor WCET</td><td id='sw'>--</td></tr>"
"<tr><td>Analysis WCET</td><td id='aw'>--</td></tr>"
"<tr><td>Alarm WCET</td><td id='lw'>--</td></tr>"
"<tr><td>Processed / Dropped</td><td id='counts'>--</td></tr>"
"<tr><td>Active state bits</td><td><code id='bits'>--</code></td></tr>"
"<tr><td>Current fault reason</td><td id='reason'>--</td></tr></table>"
"<footer>ESP32-S3 · FreeRTOS · Queue · Event Group · Task Notification · Mutex · HTTP</footer>"
"</main><script>"
"function cls(id,bad,warn){let e=document.getElementById(id);e.className='value '+(bad?'bad':warn?'warn':'ok')}"
"async function refresh(){try{let r=await fetch('/api/status');let s=await r.json();"
"document.getElementById('hr').textContent=s.hr+' bpm';document.getElementById('mode').textContent=s.mode;"
"document.getElementById('alarm').textContent=s.alarm?'ACTIVE':'CLEAR';"
"document.getElementById('lead').textContent=s.lead?'CONNECTED':'DISCONNECTED';"
"document.getElementById('queue').textContent=s.queue+'/'+s.queue_capacity;"
"document.getElementById('lat').textContent=s.isr_max_us+' us';"
"document.getElementById('sw').textContent=s.sensor_wcet_us+' us';"
"document.getElementById('aw').textContent=s.analysis_wcet_us+' us';"
"document.getElementById('lw').textContent=s.alarm_wcet_us+' us';"
"document.getElementById('counts').textContent=s.processed+' / '+s.dropped;"
"document.getElementById('bits').textContent=s.event_bits;document.getElementById('reason').textContent=s.reason;"
"cls('hr',s.hr<50||s.hr>120,false);cls('mode',s.mode==='DEGRADED',s.mode==='SELF-TEST');"
"cls('alarm',s.alarm,false);cls('lead',!s.lead,false);cls('queue',false,s.queue>5);cls('lat',false,s.isr_max_us>1000);"
"}catch(e){console.log(e)}}setInterval(refresh,750);refresh();</script></body></html>";

static esp_err_t dashboard_handler(httpd_req_t *request)
{
    httpd_resp_set_type(request, "text/html");
    return httpd_resp_send(request, DASHBOARD_HTML, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t status_handler(httpd_req_t *request)
{
    device_state_t snapshot;
    copy_state(&snapshot);
    EventBits_t bits = xEventGroupGetBits(device_events) & ALL_DEVICE_BITS;
    char json[768];

    int length = snprintf(
        json, sizeof(json),
        "{\"hr\":%u,\"ecg_mv\":%d,\"lead\":%s,\"alarm\":%s,"
        "\"mode\":\"%s\",\"queue\":%u,\"queue_capacity\":%u,"
        "\"processed\":%lu,\"dropped\":%lu,\"alarms\":%lu,\"tests\":%lu,"
        "\"isr_last_us\":%llu,\"isr_max_us\":%llu,"
        "\"sensor_wcet_us\":%llu,\"analysis_wcet_us\":%llu,"
        "\"alarm_wcet_us\":%llu,\"event_bits\":\"0x%02lx\","
        "\"reason\":\"%s\"}",
        snapshot.heart_rate_bpm,
        snapshot.ecg_mv,
        snapshot.lead_connected ? "true" : "false",
        snapshot.alarm_active ? "true" : "false",
        device_mode_string(&snapshot),
        (unsigned)uxQueueMessagesWaiting(sample_queue),
        SENSOR_QUEUE_DEPTH,
        (unsigned long)snapshot.processed_samples,
        (unsigned long)snapshot.dropped_samples,
        (unsigned long)snapshot.alarm_count,
        (unsigned long)snapshot.test_count,
        (unsigned long long)snapshot.isr_latency_last_us,
        (unsigned long long)snapshot.isr_latency_max_us,
        (unsigned long long)snapshot.sensor_wcet_max_us,
        (unsigned long long)snapshot.analysis_wcet_max_us,
        (unsigned long long)snapshot.alarm_wcet_max_us,
        (unsigned long)bits,
        snapshot.fault_reason);

    if (length < 0 || length >= (int)sizeof(json)) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Status serialization failed");
    }

    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_send(request, json, length);
}

static httpd_handle_t start_web_server(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.core_id = PRO_CPU_NUM;
    config.task_priority = 4;
    config.stack_size = 6144;

    httpd_handle_t server = NULL;
    if (httpd_start(&server, &config) != ESP_OK) {
        ESP_LOGE(TAG, "Unable to start HTTP server");
        return NULL;
    }

    const httpd_uri_t root_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = dashboard_handler,
        .user_ctx = NULL,
    };
    const httpd_uri_t status_uri = {
        .uri = "/api/status",
        .method = HTTP_GET,
        .handler = status_handler,
        .user_ctx = NULL,
    };

    httpd_register_uri_handler(server, &root_uri);
    httpd_register_uri_handler(server, &status_uri);
    return server;
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_data;

    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT &&
               event_id == WIFI_EVENT_STA_DISCONNECTED) {
        if (wifi_retry_count < 5) {
            wifi_retry_count++;
            esp_wifi_connect();
        } else {
            xEventGroupSetBits(wifi_events, WIFI_FAILED_BIT);
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        wifi_retry_count = 0;
        xEventGroupSetBits(wifi_events, WIFI_CONNECTED_BIT);
    }
}

static bool connect_wifi(void)
{
    wifi_events = xEventGroupCreate();
    if (wifi_events == NULL) {
        return false;
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_config));

    esp_event_handler_instance_t wifi_instance;
    esp_event_handler_instance_t ip_instance;
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL, &wifi_instance));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL, &ip_instance));

    wifi_config_t wifi_config = {0};
    snprintf((char *)wifi_config.sta.ssid,
             sizeof(wifi_config.sta.ssid), "%s", WIFI_SSID);
    snprintf((char *)wifi_config.sta.password,
             sizeof(wifi_config.sta.password), "%s", WIFI_PASSWORD);
    wifi_config.sta.threshold.authmode = WIFI_AUTH_OPEN;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    EventBits_t bits = xEventGroupWaitBits(
        wifi_events, WIFI_CONNECTED_BIT | WIFI_FAILED_BIT,
        pdFALSE, pdFALSE, pdMS_TO_TICKS(15000));

    return (bits & WIFI_CONNECTED_BIT) != 0;
}

static void web_monitor_task(void *arg)
{
    (void)arg;

    esp_err_t nvs_result = nvs_flash_init();
    if (nvs_result == ESP_ERR_NVS_NO_FREE_PAGES ||
        nvs_result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    } else {
        ESP_ERROR_CHECK(nvs_result);
    }

    if (connect_wifi()) {
        if (start_web_server() != NULL) {
            ESP_LOGI(TAG, "Web dashboard ready on HTTP port 80");
        }
    } else {
        ESP_LOGW(TAG, "Wi-Fi unavailable; serial verification monitor remains active");
    }

    vTaskDelete(NULL);
}
#endif /* USE_WEB_MONITOR */

/* -------------------------------------------------------------------------- */
/* Startup                                                                     */
/* -------------------------------------------------------------------------- */

static void configure_hardware(void)
{
    gpio_config_t button_config = {
        .pin_bit_mask = 1ULL << BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&button_config));

    gpio_config_t pulse_config = {
        .pin_bit_mask = 1ULL << ISR_PULSE_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&pulse_config));
    gpio_set_level(ISR_PULSE_GPIO, 0);

    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(BUTTON_GPIO, service_test_isr, NULL));
}

void app_main(void)
{
    ESP_LOGI(TAG, "============================================================");
    ESP_LOGI(TAG, "CONNECTED PATIENT SAFETY CONTROLLER — FINAL RTS CAPSTONE");
    ESP_LOGI(TAG, "Educational portfolio prototype; NOT FOR CLINICAL USE");
    ESP_LOGI(TAG, "============================================================");

    sample_queue = xQueueCreate(SENSOR_QUEUE_DEPTH, sizeof(patient_sample_t));
    device_events = xEventGroupCreate();
    state_mutex = xSemaphoreCreateMutex();
#if !USE_DIRECT_NOTIFICATION
    safety_input_sem = xSemaphoreCreateBinary();
#endif

    if (sample_queue == NULL || device_events == NULL || state_mutex == NULL
#if !USE_DIRECT_NOTIFICATION
        || safety_input_sem == NULL
#endif
    ) {
        ESP_LOGE(TAG, "Fatal startup error: FreeRTOS object creation failed");
        abort();
    }

    memset(&state, 0, sizeof(state));
    state.lead_connected = true;
    state.heart_rate_bpm = 72;
    snprintf(state.fault_reason, sizeof(state.fault_reason), "System initializing");

    /* Rate-monotonic / safety-oriented priority plan, all critical work Core 1:
     *   16 service-test bottom half — asynchronous critical input
     *   15 sensor acquisition         — 10 ms period
     *   14 alarm response             — 50 ms supervisory loop
     *   12 safety analysis            — queue-driven, <=50 ms timeout
     *    3 verification monitor       — 2 s evidence reporting
     * Web server is isolated on Core 0 so display traffic cannot delay Core 1. */
    if (xTaskCreatePinnedToCore(safety_input_task, "safety_input", 4096,
                                NULL, 16, &safety_input_handle, APP_CPU_NUM) != pdPASS ||
        safety_input_handle == NULL) {
        ESP_LOGE(TAG, "Fatal startup error: safety_input task creation failed");
        abort();
    }
    if (xTaskCreatePinnedToCore(sensor_acquisition_task, "sensor_10ms", 4096,
                                NULL, 15, NULL, APP_CPU_NUM) != pdPASS) {
        ESP_LOGE(TAG, "Fatal startup error: sensor task creation failed");
        abort();
    }
    if (xTaskCreatePinnedToCore(alarm_response_task, "alarm_response", 4096,
                                NULL, 14, NULL, APP_CPU_NUM) != pdPASS) {
        ESP_LOGE(TAG, "Fatal startup error: alarm task creation failed");
        abort();
    }
    if (xTaskCreatePinnedToCore(safety_analysis_task, "safety_analysis", 4096,
                                NULL, 12, NULL, APP_CPU_NUM) != pdPASS) {
        ESP_LOGE(TAG, "Fatal startup error: analysis task creation failed");
        abort();
    }
    if (xTaskCreatePinnedToCore(verification_monitor_task, "verification", 4096,
                                NULL, 3, NULL, APP_CPU_NUM) != pdPASS) {
        ESP_LOGE(TAG, "Fatal startup error: verification task creation failed");
        abort();
    }

#if USE_WEB_MONITOR
    if (xTaskCreatePinnedToCore(web_monitor_task, "web_monitor", 6144,
                                NULL, 4, NULL, PRO_CPU_NUM) != pdPASS) {
        ESP_LOGE(TAG, "Fatal startup error: web monitor task creation failed");
        abort();
    }
#endif

    configure_hardware();

    ESP_LOGI(TAG, "Final IPC path: %s",
#if USE_DIRECT_NOTIFICATION
             "direct-to-task notification"
#else
             "binary semaphore"
#endif
    );
    ESP_LOGI(TAG, "Queue depth=%d samples (%d ms burst capacity), policy=drop oldest",
             SENSOR_QUEUE_DEPTH, SENSOR_QUEUE_DEPTH * SENSOR_PERIOD_MS);
    ESP_LOGI(TAG, "Press GPIO %d to inject a controlled sensor-disconnect fault",
             BUTTON_GPIO);
    ESP_LOGI(TAG, "Scope GPIO %d for ISR execution pulse", ISR_PULSE_GPIO);
}
