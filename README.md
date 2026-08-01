# Connected Patient Safety Controller

**Real-Time Systems Final Portfolio — Summer 2026**  
**Author:** Dawson Semonasky  
**Target role:** Electrical / Embedded Engineer in Medical Devices  
**Platform:** ESP32-S3 · ESP-IDF · FreeRTOS · Wokwi

> The Connected Patient Safety Controller is a dual-core embedded prototype that produces simulated cardiac data at 100 Hz, checks it through a FreeRTOS safety pipeline, and demonstrates alarm activation, degraded operation, and verified recovery after an injected sensor disconnect.

> **Educational-use notice:** The patient measurements are simulated. This project is not clinically validated, is not intended for patient care, and is not a Stryker product.

## Portfolio Links

Replace each placeholder before submitting.

| Deliverable | Link |
|---|---|
| GitHub Pages | `REPLACE_WITH_GITHUB_PAGES_URL` |
| Wokwi project | `REPLACE_WITH_WOKWI_URL` |
| Demo video | `REPLACE_WITH_YOUTUBE_URL` |

## 1. Project Overview

This capstone combines ideas from Apps 1–5 into one medical-device-themed system. A periodic sensor task produces a simulated heart-rate and ECG sample every 10 ms. The samples move through a bounded FreeRTOS queue to a safety-analysis task. The analysis task checks whether the sensor is connected, whether new data arrived before a timeout, and whether the heart-rate value is within its configured range.

The system also includes a controlled service-test input on GPIO 18. Pressing the button creates an interrupt and wakes a high-priority bottom-half task through a direct task notification. The bottom half starts a five-second simulated sensor disconnect. During the fault, the controller raises an alarm, enters degraded mode, and keeps its other tasks running. After the sensor reconnects, the system requires five consecutive valid samples before clearing the alarm.

The project is tailored toward an electrical or embedded engineering role in the medical-device field. Its purpose is not to reproduce a commercial patient monitor. Its purpose is to demonstrate how real-time scheduling, interrupts, IPC, shared-state protection, timing evidence, and fault handling fit together in one embedded system.

## 2. What Is Simulated and What Is Real

### Simulated inputs

- Heart-rate values
- ECG waveform values
- Sensor lead connection state
- The five-second sensor-disconnect fault

### Behavior that executes live in Wokwi

- The 10 ms FreeRTOS periodic task
- Queue sends, receives, depth, and overflow policy
- GPIO interrupt handling
- Direct task notification from ISR to task
- ISR-to-task wake-latency measurement
- Fixed task priorities and core pinning
- Event-group state transitions
- Mutex-protected shared-state updates
- Alarm and degraded-mode logic
- Five-sample recovery validation
- Maximum observed task execution times
- Heartbeat counters and dropped-sample tracking

The values representing a patient are simulated, but the real-time architecture and measurements are produced by the running ESP32-S3 simulation.

## 3. Application Lineage

| Course application | Reused or enhanced element | Final integration |
|---|---|---|
| **App 1 — Web monitoring** | Wi-Fi and HTTP status page | Optional Core-0 patient-safety dashboard |
| **App 2 — Scheduling** | Periodic tasks, priorities, core pinning, WCET | 10 ms sensor acquisition and timing evidence |
| **App 3 — Interrupt latency** | GPIO ISR, debounce, GPIO 19 timing pulse, notification/semaphore comparison | Service-test command and measured ISR-to-task response |
| **App 4 — Synchronization** | Mutex and priority inheritance | Consistent multi-field device-state snapshots |
| **App 5 — IPC pipeline** | Queue, event group, direct notification | Sensor-to-analysis pipeline and system-wide safety flags |

## 4. Requirements and Verification Plan

| ID | Requirement | Verification |
|---|---|---|
| RTS-01 | The sensor task shall release every 10 ms on Core 1. | Source inspection and heartbeat growth |
| RTS-02 | Sensor samples shall pass through an eight-item queue. | Source inspection and live queue-depth output |
| RTS-03 | A missing sample for 50 ms shall activate an alarm. | Timeout fault test |
| RTS-04 | GPIO 18 shall invoke a minimal ISR. | Source inspection and GPIO 19 timing pulse |
| RTS-05 | The ISR shall defer fault handling to a task. | Direct-notification path and serial trace |
| RTS-06 | The system shall measure ISR-to-task latency. | Service-test log |
| RTS-07 | Device-wide safety conditions shall use event-group bits. | Event-bit output and source inspection |
| RTS-08 | Shared multi-field state shall be protected by a mutex. | Source inspection |
| RTS-09 | A sensor disconnect shall activate alarm and degraded modes. | Fault-injection run |
| RTS-10 | Recovery shall require five consecutive valid samples. | Fault-recovery trace |
| RTS-11 | The system shall report WCET, heartbeats, queue depth, and drops. | Repeating `VERIFY` output |
| RTS-12 | Web traffic shall not execute on the critical Core-1 path. | Core assignment inspection |

## 5. System Architecture

![Connected Patient Safety Controller architecture](docs/architecture.svg)

```text
GPIO 18 button
      ↓
Minimal ISR ──→ GPIO 19 timing pulse
      ↓ direct task notification
Safety-input bottom half
      ↓ starts five-second fault
Sensor acquisition task, 10 ms
      ↓ patient_sample_t
Queue, depth 8
      ↓
Safety-analysis task
      ↓
Event-group flags + mutex-protected device state
      ↓
Alarm response · Serial verification · Optional HTTP dashboard
```

The critical sensor and safety tasks run on Core 1. The optional HTTP dashboard runs on Core 0 so network activity cannot delay the real-time pipeline.

## 6. Task Table and Timing Evidence

Fill in the final measured values from your representative Wokwi run. The code now prints the `VERIFY` line with `printf()`, so it remains visible even if information-level ESP-IDF logs are filtered.

| Component | Period or trigger | Priority | Core | Main purpose | Final evidence |
|---|---:|---:|---:|---|---|
| `service_test_isr` | GPIO 18 falling edge | ISR | Hardware | Timestamp, GPIO 19 pulse, task wake-up | Logic-analyzer pulse |
| `safety_input_task` | Direct notification | 16 | 1 | Measure wake latency and start service test | `___ µs` latency |
| `sensor_acquisition_task` | 10 ms | 15 | 1 | Produce patient samples | `___ µs` maximum observed execution |
| `alarm_response_task` | 50 ms | 14 | 1 | Report alarm and mode transitions | `___ µs` maximum observed execution |
| `safety_analysis_task` | Queue-driven, 50 ms timeout | 12 | 1 | Check sample safety and recovery | `___ µs` maximum observed execution |
| `verification_monitor_task` | 2 s | 3 | 1 | Print timing and heartbeat evidence | Increasing heartbeat counts |
| `web_monitor_task` | Client/network driven | 4 | 0 | Noncritical browser dashboard | Core-0 isolation |

Full table: [`TASK_TABLE.md`](TASK_TABLE.md)

### Expected verification output

```text
VERIFY mode=NORMAL HR=73 lead=OK alarm=OFF q=0/8 bits=0x03
WCET[sen=___ ana=___ alarm=___]us HB[___,___,___,___] dropped=0
```

The heartbeat counters should increase every two seconds. The sensor and analysis counters should rise much faster than the alarm and service-input counters because their release conditions are different.

## 7. Queue Contract and Back Pressure

| Contract item | Design |
|---|---|
| Producer | `sensor_acquisition_task` |
| Consumer | `safety_analysis_task` |
| Data | `patient_sample_t` |
| Nominal rate | 100 samples per second |
| Queue depth | 8 samples |
| Burst capacity | 80 ms |
| Full-queue policy | Drop oldest and preserve newest |
| Receive timeout | 50 ms |
| Timeout response | Alarm and degraded mode |

The queue stores:

\[
8\ \text{samples}\times10\ \text{ms/sample}=80\ \text{ms}
\]

If the queue becomes full, the system removes the oldest sample and keeps the newest one. In this prototype, the current safety condition is more useful than stale data. Every dropped sample is counted so the loss is visible rather than silent.

## 8. IPC and Synchronization Decisions

### Direct task notification

The service-test interrupt has one producer and one consumer. A direct task notification is appropriate because the ISR only needs to wake one specific task quickly. It avoids creating a separate semaphore object and had less overhead in my App 3 measurements.

The build can still be changed to:

```c
#define USE_DIRECT_NOTIFICATION 0
```

to repeat the binary-semaphore comparison.

### Event group

The event group stores independent system conditions such as sensor-ready, patient-safe, alarm-active, degraded-mode, and self-test-active. Several tasks can inspect the same bit set without passing separate semaphores for each condition.

### Mutex

The shared `device_state_t` contains several related fields. A mutex ensures that the dashboard or monitor does not read the structure halfway through another task's update. A mutex is used rather than a binary semaphore because it includes ownership and priority inheritance.

## 9. Interrupt Top Half and Bottom Half

The ISR intentionally does very little:

1. rejects button bounce,
2. records the interrupt-entry time,
3. pulses GPIO 19,
4. wakes `safety_input_task`,
5. requests a context switch when appropriate.

The bottom-half task performs the longer work:

- calculates ISR-to-task latency,
- updates test counters,
- starts the five-second fault,
- updates system state,
- prints the service-test result.

This keeps interrupt work bounded and prevents logging or blocking operations inside the ISR.

## 10. Fault Injection and Graceful Degradation

### Normal mode

- Sensor lead connected
- Heart rate within configured limits
- Alarm off
- Heartbeats increasing
- Samples moving through the queue

### Injected fault

Pressing the blue Wokwi button starts a five-second sensor disconnect.

Expected output:

```text
ALARM ACTIVE | mode=SELF-TEST | HR=72 bpm |
lead=DISCONNECTED | Patient sensor disconnected
```

### Degraded mode and recovery

After the five-second fault ends, connected data returns. The controller does not clear the alarm after only one valid sample. It waits for five consecutive valid samples.

Expected transition:

```text
ALARM ACTIVE | mode=DEGRADED | HR=74 bpm |
lead=connected | Confirming stable recovery data
```

After the recovery streak is complete, the system returns to `NORMAL`.

![Wokwi serial evidence showing fault and recovery](evidence/fault-recovery-serial-output.png)

## 11. Hazard Analysis

| ID | Failure condition | Possible effect | Design control | Verification |
|---|---|---|---|---|
| HZ-01 | Sensor lead disconnects | Invalid patient data is accepted | Lead-status check, alarm, degraded mode | Button fault test |
| HZ-02 | Sensor pipeline stops | Stale or missing data | 50 ms queue receive timeout | Timeout test |
| HZ-03 | Consumer falls behind | Queue overflow and data loss | Bounded queue, drop-oldest, drop counter | Stress run |
| HZ-04 | ISR performs too much work | Delayed higher-priority processing | Minimal ISR and deferred bottom half | Source review and latency measurement |
| HZ-05 | Shared state is read during an update | Inconsistent display or decision | Priority-inheritance mutex | Source review |
| HZ-06 | One temporary valid sample clears a fault | False recovery | Five consecutive valid samples | Recovery trace |
| HZ-07 | Web activity delays safety tasks | Timing interference | Web server isolated on Core 0 | Core-assignment review |

Full analysis: [`HAZARD_ANALYSIS.md`](HAZARD_ANALYSIS.md)

## 12. Industry-Standard Mapping

This classroom project does not claim compliance, certification, or clinical approval. It only demonstrates ideas that are relevant to a regulated engineering process.

| Portfolio practice | Related engineering idea |
|---|---|
| Hazard table with controls | Risk-management thinking similar to ISO 14971 |
| Defined software tasks and interfaces | Medical-device software lifecycle thinking similar to IEC 62304 |
| Fault injection and recovery test | Verification and robustness testing |
| Measured latency, WCET, and heartbeats | Objective design evidence |
| Educational-use limitation | Clear intended-use boundary |
| Repository and configuration flags | Basic configuration management |

## 13. Why This Matters for Medical Devices

One of the biggest lessons I learned is that real-time systems are not only about being fast. They are about completing the correct work predictably and before the deadline.

A medical monitor may need to sample a signal, analyze it, update the display, send an alert, and log the result. All of those tasks matter, but they do not all have the same priority. An alert caused by an unsafe condition should not have to wait behind a display update or a logging task.

This project shows that organization directly in the architecture:

- the 10 ms sensor task has a high priority,
- the ISR does only immediate work,
- the bottom half handles longer processing,
- each IPC primitive has a specific purpose,
- noncritical web traffic is separated from the critical core,
- the failure response is planned rather than accidental.

## 14. Running the Project

1. Import the repository into Wokwi as an ESP-IDF project.
2. Confirm that `USE_WEB_MONITOR` is set to `0` for the most reliable serial demonstration.
3. Start the simulation.
4. Wait for repeating `VERIFY` lines.
5. Press the blue GPIO 18 button once.
6. Observe `SELF-TEST`, alarm activation, degraded mode, and recovery.
7. Record the latency and maximum observed execution values.
8. Add a screenshot named `evidence/final-verify-output.png`.

### Build controls

Reliable serial evidence:

```c
#define USE_WEB_MONITOR 0
```

Optional HTTP dashboard:

```c
#define USE_WEB_MONITOR 1
```

Final notification design:

```c
#define USE_DIRECT_NOTIFICATION 1
```

App 3 comparison mode:

```c
#define USE_DIRECT_NOTIFICATION 0
```

## 15. Demo Video Plan

| Time | Content |
|---:|---|
| 0:00–0:30 | Introduce the medical theme and define the system in one sentence |
| 0:30–1:30 | Show normal operation and explain the live verification values |
| 1:30–2:30 | Walk through the architecture and task table |
| 2:30–3:30 | Inject the sensor-disconnect fault and explain degraded operation |
| 3:30–4:00 | Explain what is simulated, what is measured, and what would scale to production |

## 16. What Would Scale to Production

A production design would require:

- a real sensor and analog front end,
- ADC or digital-sensor driver integration,
- tests on physical target hardware,
- watchdog and brownout recovery,
- hardware isolation and electrical protection,
- requirements traceability,
- automated unit and integration tests,
- formal timing and blocking analysis,
- cybersecurity controls,
- EMC, environmental, clinical, and regulatory validation.

## 17. Final Reflection

My public reflection is available in [`FINAL_REFLECTION.md`](FINAL_REFLECTION.md).

## 18. AI Use Disclosure

See [`AI_USE.md`](AI_USE.md).

## Repository Structure

```text
Semonasky-FINAL-RTS26Summer/
├── README.md
├── FINAL_REFLECTION.md
├── TASK_TABLE.md
├── HAZARD_ANALYSIS.md
├── AI_USE.md
├── index.html
├── docs/
│   ├── index.html
│   └── architecture.svg
├── evidence/
├── main/
│   ├── CMakeLists.txt
│   └── main.c
├── CMakeLists.txt
├── diagram.json
└── wokwi.toml
```

## Author

**Dawson Semonasky**  
Electrical Engineering Student, University of Central Florida  
Interested in real-time embedded systems and medical-device engineering
